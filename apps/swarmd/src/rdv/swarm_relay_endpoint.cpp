// ============================================================================
// SwarmRelayEndpoint 实现：收帧循环 + 密文转发（DDC-003）
//
// 背压落点（§4）：DATA 转发是同步 send——每连接 SO_SNDTIMEO 有界写，
// 写超时（EAGAIN）判拥塞 → 拥塞拆除；其余写失败判对端已坏 → shutdown
// 唤醒对端会话线程自行摘表。无服务端缓冲队列。
// ============================================================================

#include "swarm_relay_endpoint.hpp"

#include "rpc/websocket_frame.hpp"
#include <falcon/logger.hpp>

#include "../common/swarm_crypto.hpp"
#include "../common/swarm_protocol.hpp"
#include "../common/swarm_relay_proto.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstring>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace falcon::swarm {

namespace ws = falcon::daemon::rpc;

namespace {

using recv_send_size_t =
#ifdef _WIN32
    int;
#else
    ssize_t;
#endif

int socket_shutdown(int fd) {
#ifdef _WIN32
    return ::shutdown(static_cast<SOCKET>(fd), SD_BOTH);
#else
    return ::shutdown(fd, SHUT_RDWR);
#endif
}

bool send_all(int fd, const std::string& data) {
    std::size_t sent = 0;
    while (sent < data.size()) {
#ifdef _WIN32
        const recv_send_size_t n = ::send(
            fd, data.data() + sent,
            static_cast<recv_send_size_t>(data.size() - sent), 0);
#else
        const recv_send_size_t n =
            ::send(fd, data.data() + sent, data.size() - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) {
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

// 转发写超时（SO_SNDTIMEO，秒级粒度；≥1s）
void set_send_timeout(int fd, std::chrono::seconds timeout) {
    const int secs =
        std::max(1, static_cast<int>(std::chrono::duration_cast<
                                     std::chrono::seconds>(timeout)
                                     .count()));
#ifdef _WIN32
    const DWORD ms = static_cast<DWORD>(secs) * 1000;
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&ms), sizeof(ms));
#else
    timeval tv{};
    tv.tv_sec = secs;
    tv.tv_usec = 0;
    (void)::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO,
                       reinterpret_cast<const char*>(&tv), sizeof(tv));
#endif
}

// 写失败归因：EAGAIN/EWOULDBLOCK = SO_SNDTIMEO 到期 = 拥塞；其余 = 断连
bool send_error_is_congestion() {
#ifdef _WIN32
    const int err = WSAGetLastError();
    return err == WSAEWOULDBLOCK || err == WSAETIMEDOUT;
#else
    const int err = errno;
    return err == EAGAIN || err == EWOULDBLOCK;
#endif
}

// relay 控制帧形状门：nonce 恒 hex32（make_challenge_value 同源）、
// 签名恒 hex128、临时 X25519 公钥恒 hex64、node_id 恒 hex32
bool shape_ok(const std::string& nonce, const std::string& sig,
              const std::string& eph_pub) {
    return is_hex_string(nonce, 32) && is_hex_string(sig, 128) &&
           is_hex_string(eph_pub, 64);
}

bool verify_payload_sig(const std::vector<uint8_t>& pubkey_der,
                        const char* method, const std::string& nonce,
                        const std::string& canonical_params,
                        const std::string& sig_hex) {
    return SwarmCrypto::verify(
        pubkey_der, signing_payload(method, nonce, canonical_params), sig_hex);
}

}  // namespace

SwarmRelayEndpoint::SwarmRelayEndpoint(SwarmRelayState& state) : state_(state) {}

SwarmRelayEndpoint::~SwarmRelayEndpoint() { shutdown_all(); }

void SwarmRelayEndpoint::shutdown_all() {
    std::vector<int> fds;
    {
        std::lock_guard<std::mutex> lock(conns_mutex_);
        for (const auto& kv : conns_) {
            fds.push_back(kv.first);
        }
    }
    for (int fd : fds) {
        socket_shutdown(fd);
    }
}

void SwarmRelayEndpoint::run_connection(int fd) {
    set_send_timeout(fd, state_.send_timeout());

    auto conn = std::make_shared<ConnState>();
    {
        std::lock_guard<std::mutex> lock(conns_mutex_);
        conns_[fd] = conn;
    }

    ws::WsFrameParser parser;
    char tmp[4096];
    bool disconnect = false;
    while (!disconnect) {
        const recv_send_size_t n =
            ::recv(fd, tmp, static_cast<recv_send_size_t>(sizeof(tmp)), 0);
        if (n <= 0) {
            break;
        }
        parser.feed(tmp, static_cast<std::size_t>(n));
        if (parser.error()) {
            // 协议违规：CLOSE 1002（0x03EA 大端状态码）
            (void)send_all(fd, ws::ws_encode_frame(ws::WS_OP_CLOSE,
                                                   std::string("\x03\xEA", 2)));
            break;
        }
        for (const ws::WsFrame& frame : parser.pop_messages()) {
            switch (frame.opcode) {
                case ws::WS_OP_BINARY: {
                    RelayFrame relay;
                    if (!decode_relay_frame(
                            reinterpret_cast<const uint8_t*>(
                                frame.payload.data()),
                            frame.payload.size(), relay)) {
                        deliver_close(fd, "", kRelayCloseReasonBadframe);
                        disconnect = true;
                        break;
                    }
                    handle_frame(fd, relay);
                    break;
                }
                case ws::WS_OP_TEXT:
                    break;  // relay 面纯二进制；TEXT 保留（忽略）
                case ws::WS_OP_PING:
                    {
                        std::lock_guard<std::mutex> send_lock(conn->send_mutex);
                        disconnect =
                            !send_all(fd, ws::ws_encode_frame(ws::WS_OP_PONG,
                                                              frame.payload));
                    }
                    break;
                case ws::WS_OP_CLOSE:
                    disconnect = true;
                    break;
                default:
                    break;
            }
            if (disconnect) {
                break;
            }
        }
    }

    {
        std::lock_guard<std::mutex> lock(conns_mutex_);
        conns_.erase(fd);
    }
    // 断开可观测：连接在册身份一并落日志（会话断开排障依赖它）
    const std::string departed = state_.node_of_fd(fd);
    if (!departed.empty()) {
        FALCON_LOG_INFO_STREAM(
            "relay: connection unbound from node " << departed);
    }
    // 级联拆除该身份名下会话，对端 CLOSE 锁外派发
    dispatch_teardowns(state_.unbind_connection(fd));
}

void SwarmRelayEndpoint::dispatch_teardowns(
    const std::vector<RelayTeardown>& teardowns) {
    for (const RelayTeardown& td : teardowns) {
        dispatch_one(td);
    }
}

void SwarmRelayEndpoint::dispatch_one(const RelayTeardown& td) {
    if (td.initiator_fd >= 0) {
        deliver_close(td.initiator_fd, td.sid, td.reason);
    }
    if (td.acceptor_fd >= 0) {
        deliver_close(td.acceptor_fd, td.sid, td.reason);
    }
}

void SwarmRelayEndpoint::deliver_close(int fd, const std::string& sid,
                                       const std::string& reason) {
    RelayFrame frame;
    frame.type = kRelayTypeClose;
    frame.sid = sid;
    const std::string payload = build_close_payload(RelayClosePayload{sid, reason});
    frame.payload.assign(payload.begin(), payload.end());
    const SendStatus st = send_relay_frame(fd, frame);
    if (st != SendStatus::kOk) {
        socket_shutdown(fd);  // 唤醒对端会话线程自行收尾
    }
}

SwarmRelayEndpoint::SendStatus SwarmRelayEndpoint::send_relay_frame(
    int fd, const RelayFrame& frame) {
    std::shared_ptr<ConnState> conn;
    {
        std::lock_guard<std::mutex> lock(conns_mutex_);
        const auto it = conns_.find(fd);
        if (it == conns_.end()) {
            return SendStatus::kFail;
        }
        conn = it->second;
    }
    const std::vector<uint8_t> wire = encode_relay_frame(frame);
    std::lock_guard<std::mutex> send_lock(conn->send_mutex);
    if (send_all(fd, ws::ws_encode_frame(ws::WS_OP_BINARY,
                                         std::string(wire.begin(),
                                                     wire.end())))) {
        return SendStatus::kOk;
    }
    return send_error_is_congestion() ? SendStatus::kCongestion
                                      : SendStatus::kFail;
}

void SwarmRelayEndpoint::handle_frame(int fd, const RelayFrame& frame) {
    const std::string payload(frame.payload.begin(), frame.payload.end());
    switch (frame.type) {
        case kRelayTypeIdent:
            handle_ident(fd, payload);
            break;
        case kRelayTypeOpen:
            handle_open(fd, payload);
            break;
        case kRelayTypeAccept:
            handle_accept(fd, payload);
            break;
        case kRelayTypeData:
            handle_data(fd, frame);
            break;
        case kRelayTypeClose:
            handle_close_frame(fd, payload);
            break;
        default:
            break;  // OFFER/OPENED 是服务端→端方向；未知类型忽略（前向兼容）
    }
}

void SwarmRelayEndpoint::handle_ident(int fd, const std::string& payload_json) {
    const auto p = parse_ident_payload(payload_json);
    if (!p.has_value() || !is_hex_string(p->node_id, 32) ||
        !is_hex_string(p->pubkey, 88) ||
        fingerprint_from_pubkey_hex(p->pubkey) != p->node_id ||
        !verify_payload_sig(SwarmCrypto::hex_to_bytes(p->pubkey),
                            kRelayMethodIdent, p->nonce,
                            ident_signing_params(*p), p->sig)) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }

    switch (state_.bind_connection(fd, p->node_id, p->pubkey)) {
        case SwarmRelayState::BindError::kOk: {
            RelayFrame ack;
            ack.type = kRelayTypeIdent;
            const std::string body = build_ident_ack_payload();
            ack.payload.assign(body.begin(), body.end());
            if (send_relay_frame(fd, ack) != SendStatus::kOk) {
                socket_shutdown(fd);
            }
            FALCON_LOG_INFO_STREAM("relay: connection bound to node "
                                   << p->node_id);
            break;
        }
        case SwarmRelayState::BindError::kNotRegistered:
            state_.note_auth_rejection();
            deliver_close(fd, "", kRelayCloseReasonRejected);
            break;
        default:  // kFdBusy / kNodeBusy / kBadIdentity
            state_.note_auth_rejection();
            deliver_close(fd, "", kRelayCloseReasonRejected);
            break;
    }
}

void SwarmRelayEndpoint::handle_open(int fd, const std::string& payload_json) {
    const std::string sender = state_.node_of_fd(fd);
    if (sender.empty()) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }
    const auto p = parse_open_payload(payload_json);
    if (!p.has_value() || !is_hex_string(p->to, 32) ||
        !shape_ok(p->nonce, p->sig, p->eph_pub)) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }
    const std::vector<uint8_t> sender_pub =
        SwarmCrypto::hex_to_bytes(state_.pubkey_of_fd(fd));
    if (!verify_payload_sig(sender_pub, kRelayMethodOpen, p->nonce,
                            open_signing_params(*p), p->sig)) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }
    if (p->to == sender) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }

    std::string sid;
    switch (state_.create_pending(sender, p->to,
                                  SwarmRelayState::Clock::now(), sid)) {
        case SwarmRelayState::OpenError::kOk:
            break;
        case SwarmRelayState::OpenError::kMaxSessions:
            FALCON_LOG_INFO_STREAM("relay: open rejected (max sessions)");
            deliver_close(fd, "", kRelayCloseReasonRejected);
            return;
        default:  // kInitiatorUnbound / kTargetOffline
            FALCON_LOG_INFO_STREAM("relay: open rejected (target offline)");
            deliver_close(fd, "", kRelayCloseReasonRejected);
            return;
    }

    // OFFER：发起端签名材料原样透传（服务端不改一字）
    RelayFrame offer;
    offer.type = kRelayTypeOffer;
    offer.sid = sid;
    RelayOfferPayload offer_payload;
    offer_payload.sid = sid;
    offer_payload.from = sender;
    offer_payload.from_pub = state_.pubkey_of_fd(fd);
    offer_payload.eph_pub = p->eph_pub;
    offer_payload.nonce = p->nonce;
    offer_payload.sig = p->sig;
    const std::string body = build_offer_payload(offer_payload);
    offer.payload.assign(body.begin(), body.end());

    const int acceptor_fd = state_.fd_of_node(p->to);
    if (acceptor_fd < 0) {
        state_.discard_session(sid);  // 目标连接竞态消失
        return;
    }
    if (send_relay_frame(acceptor_fd, offer) != SendStatus::kOk) {
        state_.discard_session(sid);
        socket_shutdown(acceptor_fd);
    }
}

void SwarmRelayEndpoint::handle_accept(int fd, const std::string& payload_json) {
    const std::string sender = state_.node_of_fd(fd);
    if (sender.empty()) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }
    const auto p = parse_accept_payload(payload_json);
    if (!p.has_value() || !shape_ok(p->nonce, p->sig, p->eph_pub)) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }
    const std::vector<uint8_t> sender_pub =
        SwarmCrypto::hex_to_bytes(state_.pubkey_of_fd(fd));
    if (!verify_payload_sig(sender_pub, kRelayMethodAccept, p->nonce,
                            accept_signing_params(*p), p->sig)) {
        state_.note_auth_rejection();
        deliver_close(fd, p->sid, kRelayCloseReasonRejected);
        return;
    }

    // 角色门在 state（sid 存在 + PENDING + acceptor 匹配）
    RelaySessionInfo info;
    if (!state_.session_info(p->sid, info) ||
        !state_.confirm_pending(p->sid, sender)) {
        state_.note_auth_rejection();
        deliver_close(fd, p->sid, kRelayCloseReasonRejected);
        return;
    }

    // 发起端全量 OPENED（携带接受端签名材料，发起端据此验签 + 派生密钥）
    RelayFrame opened;
    opened.type = kRelayTypeOpened;
    opened.sid = p->sid;
    RelayOpenedPayload opened_payload;
    opened_payload.sid = p->sid;
    opened_payload.to = sender;
    opened_payload.to_pub = state_.pubkey_of_fd(fd);
    opened_payload.eph_pub = p->eph_pub;
    opened_payload.nonce = p->nonce;
    opened_payload.sig = p->sig;
    const std::string body = build_opened_payload(opened_payload);
    opened.payload.assign(body.begin(), body.end());

    const int initiator_fd = state_.fd_of_node(info.initiator);
    if (initiator_fd < 0) {
        state_.discard_session(p->sid);
        return;
    }
    const SendStatus st = send_relay_frame(initiator_fd, opened);
    if (st == SendStatus::kCongestion) {
        dispatch_one(state_.teardown_congestion(p->sid).value_or(RelayTeardown{}));
        return;
    }
    if (st == SendStatus::kFail) {
        state_.discard_session(p->sid);
        socket_shutdown(initiator_fd);
        return;
    }

    // 接受端极简回执（仅 sid）
    RelayFrame ack;
    ack.type = kRelayTypeOpened;
    ack.sid = p->sid;
    const std::string ack_body = build_opened_ack_payload(p->sid);
    ack.payload.assign(ack_body.begin(), ack_body.end());
    if (send_relay_frame(fd, ack) != SendStatus::kOk) {
        socket_shutdown(fd);
    }
    FALCON_LOG_INFO_STREAM("relay: session active sid=" << p->sid
                                                        << " peers=" << info.initiator
                                                        << "/" << sender);
}

void SwarmRelayEndpoint::handle_data(int fd, const RelayFrame& frame) {
    const std::string sender = state_.node_of_fd(fd);
    if (sender.empty()) {
        state_.note_auth_rejection();
        deliver_close(fd, "", kRelayCloseReasonRejected);
        return;
    }
    if (frame.payload.size() > state_.max_frame_bytes()) {
        dispatch_one(
            state_.close_session(frame.sid, kRelayCloseReasonBadframe, sender)
                .value_or(RelayTeardown{}));
        deliver_close(fd, frame.sid, kRelayCloseReasonBadframe);
        return;
    }

    int peer_fd = -1;
    switch (state_.record_data(frame.sid, sender, frame.payload.size(),
                               SwarmRelayState::Clock::now(), peer_fd)) {
        case SwarmRelayState::DataResult::kOk:
            break;
        case SwarmRelayState::DataResult::kRateLimited: {
            FALCON_LOG_INFO_STREAM("relay: rate limit teardown sid="
                                   << frame.sid);
            dispatch_one(
                state_.close_session(frame.sid, kRelayCloseReasonRejected,
                                     sender)
                    .value_or(RelayTeardown{}));
            deliver_close(fd, frame.sid, kRelayCloseReasonRejected);
            return;
        }
        case SwarmRelayState::DataResult::kNotMember:
            state_.note_auth_rejection();
            return;
        case SwarmRelayState::DataResult::kNotActive:
            return;  // PENDING 期 DATA 丢弃（流尚未建立，无计数器连续性）
        case SwarmRelayState::DataResult::kUnknownSession:
            return;  // 已被清扫/拆除；发起端随后收 CLOSE
    }

    RelayFrame out;
    out.type = kRelayTypeData;
    out.sid = frame.sid;
    out.payload = frame.payload;  // 密文透传（服务端零知识）
    const SendStatus st = send_relay_frame(peer_fd, out);
    if (st == SendStatus::kCongestion) {
        FALCON_LOG_INFO_STREAM("relay: congestion teardown sid=" << frame.sid);
        dispatch_one(state_.teardown_congestion(frame.sid).value_or(
            RelayTeardown{}));
        deliver_close(fd, frame.sid, kRelayCloseReasonCongestion);
        return;
    }
    if (st == SendStatus::kFail) {
        socket_shutdown(peer_fd);  // 唤醒对端会话线程自行摘表级联
    }
}

void SwarmRelayEndpoint::handle_close_frame(int fd,
                                            const std::string& payload_json) {
    const std::string sender = state_.node_of_fd(fd);
    if (sender.empty()) {
        return;
    }
    const auto p = parse_close_payload(payload_json);
    if (!p.has_value()) {
        return;
    }
    dispatch_one(
        state_.close_session(p->sid, p->reason, sender).value_or(RelayTeardown{}));
}

}  // namespace falcon::swarm
