/**
 * @file relay_signaling_channel.cpp
 * @brief 受认证信令缝的 relay 背书实现——设计见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "relay_signaling_channel.hpp"

namespace falcon::swarm {
namespace {

/// 线格式：单字符类型标签 + '\n' + 载荷（描述/候选同一会话复用，标签分型）
constexpr const char* kTagDescription = "D\n";
constexpr const char* kTagCandidate = "C\n";

} // namespace

RelaySignalingChannel::RelaySignalingChannel(RelaySignalingConfig config,
                                             ClientFactory factory)
    : config_(std::move(config)), factory_(std::move(factory))
{
    linker_ = std::thread([this] { linker_loop(); });
}

RelaySignalingChannel::~RelaySignalingChannel()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    if (linker_.joinable()) {
        linker_.join();  // 有界：linker 至多滞留一轮 start+open 超时
    }
    std::lock_guard<std::mutex> lock(mutex_);
    client_.reset();  // linker 停机分支已停过；兜底释放（防异常路径残留）
}

void RelaySignalingChannel::post_description(const std::string& sdp)
{
    if (sdp.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    out_sdp_ = sdp;  // 最新描述胜出（重连重放只送最新；对端描述去重消化重复）
    if (ready_ && client_) {
        client_->send(session_id_, std::string(kTagDescription) + sdp);
    }
}

void RelaySignalingChannel::post_candidate(const std::string& candidate)
{
    if (candidate.empty()) {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex_);
    out_candidates_.push_back(candidate);
    if (ready_ && client_) {
        client_->send(session_id_, std::string(kTagCandidate) + candidate);
    }
}

falcon::net::SignalingMessage RelaySignalingChannel::wait(int timeout_ms)
{
    std::unique_lock<std::mutex> lock(mutex_);
    if (!cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms),
                      [this] { return !inbound_.empty(); })) {
        return {};  // 信令静默：空消息（消费方短片轮询，不在此判死）
    }
    falcon::net::SignalingMessage msg = std::move(inbound_.front());
    inbound_.pop_front();
    return msg;
}

bool RelaySignalingChannel::signaling_ready() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return ready_;
}

std::string RelaySignalingChannel::session_id() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return session_id_;
}

int RelaySignalingChannel::connect_attempts() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return attempts_;
}

void RelaySignalingChannel::linker_loop()
{
    int delay = config_.retry_base_ms;
    while (true) {
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (stop_) {
                return;
            }
            session_down_ = false;  // 每轮建链开始清上一链的断链信号：
                                    // 开即关（close 先于 arming 落位）时
                                    // arming 不清零，链下立即可见
        }

        // 建链一轮：factory → IDENT → 对 peer 开会话（任一步失败即整轮废）
        std::unique_ptr<SwarmRelayClient> client =
                factory_ ? factory_() : nullptr;
        bool ok = false;
        std::string sid;
        if (client) {
            client->set_message_handler(
                [this](const std::string&, const std::string& plaintext) {
                    on_relay_message(plaintext);
                });
            client->set_closed_handler(
                [this](const std::string&, const std::string&) {
                    on_session_closed();
                });
            // 受认证的对端绑定：登记对端之外的会话发起一律拒绝
            client->set_accept_policy(
                [peer = config_.peer_node](
                    const SwarmRelayClient::OfferInfo& offer) {
                    return offer.from == peer;
                });
            if (client->start()) {
                sid = client->open_session(config_.peer_node);
                // OPEN 被拒（对端未绑定）时保持 IDENT 绑定原位重试 open，
                // 不整链重建：两端各自「链断重建」的轮周期相同，会在恒定
                // RTT 下确定性反相（open 到达时对端恰在重建轮，绑定窗永
                // 不重叠）；链上重试让双方同时处于绑定态成为可达
                for (int tries = 0; sid.empty() && tries < 20; ++tries) {
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        if (stop_) {
                            break;
                        }
                    }
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(150));
                    if (client->connected()) {
                        sid = client->open_session(config_.peer_node);
                    } else {
                        break;  // 传输已断：走既有整链重建轮
                    }
                }
            }
            ok = !sid.empty();
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            ++attempts_;
            if (ok) {
                client_ = std::move(client);
                session_id_ = sid;
                ready_ = true;
                // session_down_ 不在此清零：open_session 成功与 arming
                // 之间到达的 close（开即关）必须存活到守会话处
                delay = config_.retry_base_ms;  // 成功归位基值
            }
        }
        if (!ok) {
            client.reset();  // 就地作废（析构停其 worker）
            // 指数退避等待（停机可打断）；×2 封顶
            std::unique_lock<std::mutex> lock(mutex_);
            if (stop_) {
                return;
            }
            cv_.wait_for(lock, std::chrono::milliseconds(delay),
                         [this] { return stop_; });
            if (stop_) {
                return;
            }
            delay = std::min(delay * 2, config_.retry_cap_ms);
            continue;
        }

        replay_outbound();

        // 守会话：对端关闭/传输断（session_down_）或停机（stop_）唤醒；
        // wait 释放锁，worker 回调面照常进出
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, [this] { return stop_ || session_down_; });
        }
        teardown_chain();
        if (stop_) {
            return;
        }
        // 会话断（非停机）：退避后重建
        std::unique_lock<std::mutex> lock(mutex_);
        if (stop_) {
            return;
        }
        cv_.wait_for(lock, std::chrono::milliseconds(delay),
                     [this] { return stop_; });
        if (stop_) {
            return;
        }
        delay = std::min(delay * 2, config_.retry_cap_ms);
    }
}

void RelaySignalingChannel::teardown_chain()
{
    // 见 hpp 声明注：无锁面调用
    SwarmRelayClient* client = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        client = client_.get();
        ready_ = false;
    }
    if (client) {
        client->stop();
    }
    std::lock_guard<std::mutex> lock(mutex_);
    client_.reset();
}

void RelaySignalingChannel::replay_outbound()
{
    std::string sdp;
    std::vector<std::string> candidates;
    std::string sid;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!ready_ || !client_) {
            return;
        }
        sdp = out_sdp_;
        candidates = out_candidates_;
        sid = session_id_;
    }
    // 锁外发送（socket 写）；就绪态可能在发送途中翻转，client_->send 对
    // 已停链返回 false 无害
    if (!sdp.empty()) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ready_ && client_) {
            client_->send(sid, std::string(kTagDescription) + sdp);
        }
    }
    for (const std::string& line : candidates) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (ready_ && client_) {
            client_->send(sid, std::string(kTagCandidate) + line);
        }
    }
}

void RelaySignalingChannel::on_relay_message(const std::string& plaintext)
{
    // worker 线程；只碰入站队列，短临界区
    falcon::net::SignalingMessage msg;
    if (plaintext.size() > 2 && plaintext.compare(0, 2, kTagDescription) == 0) {
        msg.sdp = plaintext.substr(2);
    } else if (plaintext.size() > 2
               && plaintext.compare(0, 2, kTagCandidate) == 0) {
        msg.candidate = plaintext.substr(2);
    } else {
        return;  // 非信令帧（会话混用防御）：不入信令队列
    }
    if (msg.empty()) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        inbound_.push_back(std::move(msg));
    }
    cv_.notify_all();
}

void RelaySignalingChannel::on_session_closed()
{
    // worker 线程：任一会话关（对端关/传输断）都按「链路断」处理——
    // 收发两条会话任一残废都是半死链，统一重建
    std::lock_guard<std::mutex> lock(mutex_);
    ready_ = false;
    session_down_ = true;
    cv_.notify_all();
}

} // namespace falcon::swarm
