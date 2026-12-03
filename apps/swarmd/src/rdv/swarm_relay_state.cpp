// ============================================================================
// SwarmRelayState 实现：会话表 + 绑定表 + 计数器（DDC-003）
// ============================================================================

#include "swarm_relay_state.hpp"

#include "../common/swarm_protocol.hpp"
#include "../common/swarm_relay_proto.hpp"

namespace falcon::swarm {

SwarmRelayState::SwarmRelayState(
    SwarmRelayConfig cfg,
    std::function<bool(const std::string&)> is_registered)
    : cfg_(std::move(cfg)),
      is_registered_(std::move(is_registered)),
      rate_limiter_(cfg_.rate_frames_per_sec, std::chrono::milliseconds(1000)) {
}

SwarmRelayState::BindError SwarmRelayState::bind_connection(
    int fd, const std::string& node_id, const std::string& pubkey_hex) {
    if (!is_hex_string(node_id, 32) || !is_hex_string(pubkey_hex, 88)) {
        return BindError::kBadIdentity;
    }
    if (is_registered_ && !is_registered_(node_id)) {
        return BindError::kNotRegistered;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    if (conns_.count(fd) > 0) {
        return BindError::kFdBusy;
    }
    if (node_to_fd_.count(node_id) > 0) {
        return BindError::kNodeBusy;
    }
    conns_.emplace(fd, BoundConn{node_id, pubkey_hex});
    node_to_fd_.emplace(node_id, fd);
    return BindError::kOk;
}

int SwarmRelayState::fd_of_node(const std::string& node_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = node_to_fd_.find(node_id);
    return it == node_to_fd_.end() ? -1 : it->second;
}

std::string SwarmRelayState::node_of_fd(int fd) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = conns_.find(fd);
    return it == conns_.end() ? std::string() : it->second.node_id;
}

std::string SwarmRelayState::pubkey_of_fd(int fd) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = conns_.find(fd);
    return it == conns_.end() ? std::string() : it->second.pubkey_hex;
}

std::vector<RelayTeardown> SwarmRelayState::unbind_connection(int fd) {
    std::vector<RelayTeardown> out;
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = conns_.find(fd);
    if (it == conns_.end()) {
        return out;
    }
    const std::string node = it->second.node_id;
    conns_.erase(it);
    node_to_fd_.erase(node);

    // 级联拆除该身份名下会话；对端仍在位则带 fd 派发 CLOSE
    for (auto sit = sessions_.begin(); sit != sessions_.end();) {
        RelaySessionInfo& s = sit->second;
        const bool is_initiator = s.initiator == node;
        const bool is_acceptor = s.acceptor == node;
        if (!is_initiator && !is_acceptor) {
            ++sit;
            continue;
        }
        const std::string& peer = is_initiator ? s.acceptor : s.initiator;
        auto pfit = node_to_fd_.find(peer);
        if (pfit != node_to_fd_.end()) {
            RelayTeardown td;
            td.sid = s.sid;
            td.reason = kRelayCloseReasonClosed;
            if (is_initiator) {
                td.acceptor_fd = pfit->second;
            } else {
                td.initiator_fd = pfit->second;
            }
            out.push_back(std::move(td));
        }
        if (s.state == RelaySessionState::kActive) {
            ++total_closed_;
        }
        sit = sessions_.erase(sit);
    }
    return out;
}

SwarmRelayState::OpenError SwarmRelayState::create_pending(
    const std::string& initiator, const std::string& to,
    Clock::time_point now, std::string& out_sid) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (initiator == to) {
        return OpenError::kTargetOffline;  // 自开会话无意义（endpoint 同款门）
    }
    if (node_to_fd_.count(initiator) == 0) {
        return OpenError::kInitiatorUnbound;
    }
    if (node_to_fd_.count(to) == 0) {
        return OpenError::kTargetOffline;
    }
    if (sessions_.size() >= cfg_.max_sessions) {
        return OpenError::kMaxSessions;
    }

    std::string sid;
    do {
        sid = make_session_id();
    } while (sessions_.count(sid) > 0);

    RelaySessionInfo s;
    s.sid = sid;
    s.initiator = initiator;
    s.acceptor = to;
    s.state = RelaySessionState::kPending;
    s.created_at = now;
    s.last_activity = now;
    sessions_.emplace(sid, std::move(s));
    out_sid = std::move(sid);
    return OpenError::kOk;
}

bool SwarmRelayState::confirm_pending(const std::string& sid,
                                      const std::string& acceptor) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end() ||
        it->second.state != RelaySessionState::kPending ||
        it->second.acceptor != acceptor) {
        return false;
    }
    it->second.state = RelaySessionState::kActive;
    it->second.last_activity = Clock::now();
    ++total_opened_;
    return true;
}

SwarmRelayState::DataResult SwarmRelayState::record_data(
    const std::string& sid, const std::string& sender, std::size_t bytes,
    Clock::time_point now, int& out_peer_fd) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
        return DataResult::kUnknownSession;
    }
    RelaySessionInfo& s = it->second;
    const bool from_initiator = s.initiator == sender;
    const bool from_acceptor = s.acceptor == sender;
    if (!from_initiator && !from_acceptor) {
        return DataResult::kNotMember;
    }
    if (s.state != RelaySessionState::kActive) {
        return DataResult::kNotActive;
    }
    if (!rate_limiter_.allow(sid, now)) {
        return DataResult::kRateLimited;
    }

    const std::string& peer = from_initiator ? s.acceptor : s.initiator;
    auto fit = node_to_fd_.find(peer);
    if (fit == node_to_fd_.end()) {
        // 对端连接已消失（未及 sweep）：按未知会话收口
        return DataResult::kUnknownSession;
    }
    out_peer_fd = fit->second;
    s.last_activity = now;
    if (from_initiator) {
        s.bytes_a2b += bytes;
        bytes_a2b_ += bytes;
    } else {
        s.bytes_b2a += bytes;
        bytes_b2a_ += bytes;
    }
    return DataResult::kOk;
}

std::optional<RelayTeardown> SwarmRelayState::close_session(
    const std::string& sid, const std::string& reason,
    const std::string& by_node) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
        return std::nullopt;
    }
    RelaySessionInfo& s = it->second;
    if (s.initiator != by_node && s.acceptor != by_node) {
        return std::nullopt;
    }
    // 发起方（by_node）自知关闭，不收回执；对端派发 CLOSE
    RelayTeardown td;
    td.sid = sid;
    td.reason = reason;
    const bool by_initiator = s.initiator == by_node;
    const std::string& peer = by_initiator ? s.acceptor : s.initiator;
    auto pfit = node_to_fd_.find(peer);
    if (pfit == node_to_fd_.end()) {
        return td;  // 对端连接已消失：无派发目标，仅记账
    }
    if (by_initiator) {
        td.acceptor_fd = pfit->second;
    } else {
        td.initiator_fd = pfit->second;
    }
    if (s.state == RelaySessionState::kActive) {
        ++total_closed_;
    }
    sessions_.erase(it);
    return td;
}

std::optional<RelayTeardown> SwarmRelayState::teardown_congestion(
    const std::string& sid) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
        return std::nullopt;
    }
    RelayTeardown td;
    td.sid = sid;
    td.reason = kRelayCloseReasonCongestion;
    auto ifit = node_to_fd_.find(it->second.initiator);
    auto afit = node_to_fd_.find(it->second.acceptor);
    if (ifit != node_to_fd_.end()) {
        td.initiator_fd = ifit->second;
    }
    if (afit != node_to_fd_.end()) {
        td.acceptor_fd = afit->second;
    }
    if (it->second.state == RelaySessionState::kActive) {
        ++total_closed_;
    }
    ++congestion_teardowns_;
    sessions_.erase(it);
    return td;
}

std::vector<RelayTeardown> SwarmRelayState::sweep(Clock::time_point now) {
    std::vector<RelayTeardown> out;
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = sessions_.begin(); it != sessions_.end();) {
        RelaySessionInfo& s = it->second;
        if (s.state == RelaySessionState::kPending) {
            if (now - s.created_at >= cfg_.offer_ttl) {
                it = sessions_.erase(it);  // 静默回收（客户端超时兜底）
                continue;
            }
            ++it;
            continue;
        }
        if (now - s.last_activity >= cfg_.idle_timeout) {
            RelayTeardown td;
            td.sid = s.sid;
            td.reason = kRelayCloseReasonIdle;
            auto ifit = node_to_fd_.find(s.initiator);
            auto afit = node_to_fd_.find(s.acceptor);
            if (ifit != node_to_fd_.end()) {
                td.initiator_fd = ifit->second;
            }
            if (afit != node_to_fd_.end()) {
                td.acceptor_fd = afit->second;
            }
            ++total_closed_;
            ++idle_reclaims_;
            it = sessions_.erase(it);
            out.push_back(std::move(td));
            continue;
        }
        ++it;
    }
    return out;
}

void SwarmRelayState::discard_session(const std::string& sid) {
    std::lock_guard<std::mutex> lock(mutex_);
    sessions_.erase(sid);
}

void SwarmRelayState::note_auth_rejection() {
    std::lock_guard<std::mutex> lock(mutex_);
    ++auth_rejections_;
}

std::size_t SwarmRelayState::active_sessions() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t n = 0;
    for (const auto& kv : sessions_) {
        if (kv.second.state == RelaySessionState::kActive) {
            ++n;
        }
    }
    return n;
}

bool SwarmRelayState::session_info(const std::string& sid,
                                   RelaySessionInfo& out) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

nlohmann::json SwarmRelayState::status_json(Clock::time_point now) {
    std::lock_guard<std::mutex> lock(mutex_);
    nlohmann::json sessions = nlohmann::json::array();
    std::size_t active = 0;
    for (const auto& kv : sessions_) {
        const RelaySessionInfo& s = kv.second;
        if (s.state == RelaySessionState::kActive) {
            ++active;
        }
        const auto idle_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - s.last_activity);
        sessions.push_back(nlohmann::json{
            {"sid", s.sid},
            {"initiator", s.initiator},
            {"acceptor", s.acceptor},
            {"state", s.state == RelaySessionState::kActive ? "active"
                                                            : "pending"},
            {"bytes_a2b", s.bytes_a2b},
            {"bytes_b2a", s.bytes_b2a},
            {"idle_ms", idle_ms.count()},
        });
    }
    return nlohmann::json{
        {"active", active},
        {"total_opened", total_opened_},
        {"total_closed", total_closed_},
        {"bytes_a2b", bytes_a2b_},
        {"bytes_b2a", bytes_b2a_},
        {"congestion_teardowns", congestion_teardowns_},
        {"idle_reclaims", idle_reclaims_},
        {"auth_rejections", auth_rejections_},
        {"sessions", std::move(sessions)},
    };
}

}  // namespace falcon::swarm
