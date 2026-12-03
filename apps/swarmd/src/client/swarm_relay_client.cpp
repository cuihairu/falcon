// ============================================================================
// SwarmRelayClient 实现（见头注释；连接形态与 SwarmWsSubscriber 同源）
// ============================================================================

#include "swarm_relay_client.hpp"

#include <rpc/websocket_frame.hpp>
#include <falcon/logger.hpp>

#include "../common/swarm_crypto.hpp"
#include "../common/swarm_protocol.hpp"

#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define poll WSAPoll
using relay_socket_t = SOCKET;
constexpr relay_socket_t kRelayInvalidSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using relay_socket_t = int;
constexpr relay_socket_t kRelayInvalidSocket = -1;
#endif

namespace falcon::swarm {

namespace {

constexpr const char* kHandshakeKey = "dGhlIHNhbXBsZSBub25jZQ==";

void relay_close_fd(int fd) {
    if (fd < 0) return;
#ifdef _WIN32
    ::closesocket(static_cast<SOCKET>(fd));
#else
    ::close(fd);
#endif
}

void relay_shutdown_fd(int fd) {
    if (fd < 0) return;
#ifdef _WIN32
    ::shutdown(static_cast<SOCKET>(fd), SD_BOTH);
#else
    ::shutdown(fd, SHUT_RDWR);
#endif
}

bool relay_send_all(int fd, const char* data, std::size_t len) {
    std::size_t sent = 0;
    while (sent < len) {
#ifdef _WIN32
        const int n = ::send(static_cast<SOCKET>(fd), data + sent,
                             static_cast<int>(len - sent), 0);
#else
        const ssize_t n = ::send(fd, data + sent, len - sent, MSG_NOSIGNAL);
#endif
        if (n <= 0) {
#ifdef _WIN32
            if (WSAGetLastError() == WSAEINTR) continue;
#else
            if (errno == EINTR) continue;
#endif
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

SwarmRelayClient::SwarmRelayClient(Config cfg) : cfg_(std::move(cfg)) {
    node_id_ = SwarmCrypto::fingerprint(cfg_.public_key_der);
}

SwarmRelayClient::~SwarmRelayClient() { stop(); }

void SwarmRelayClient::set_accept_policy(AcceptPolicy policy) {
    accept_policy_ = std::move(policy);
}

void SwarmRelayClient::set_message_handler(MessageHandler handler) {
    message_handler_ = std::move(handler);
}

void SwarmRelayClient::set_closed_handler(ClosedHandler handler) {
    closed_handler_ = std::move(handler);
}

void SwarmRelayClient::set_session_handler(SessionHandler handler) {
    session_handler_ = std::move(handler);
}

std::vector<std::uint8_t> SwarmRelayClient::session_key(
    const std::string& sid) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end() || !it->second.active) return {};
    return it->second.key;
}

std::uint8_t SwarmRelayClient::session_direction(const std::string& sid) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end() || !it->second.active) return 0;
    return it->second.send_dir;
}

std::string SwarmRelayClient::node_id() const { return node_id_; }

bool SwarmRelayClient::start() {
    if (running_.load()) return true;
    if (cfg_.port == 0 || cfg_.private_seed.size() != 32 ||
        cfg_.public_key_der.empty()) {
        return false;
    }
    stop_.store(false);
    ident_done_ = false;
    ident_ok_ = false;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        fd_ = -1;
    }

    const int fd = connect_once(nullptr);
    if (fd < 0) {
        return false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex_);
        fd_ = fd;
    }
    connected_.store(true);

    // IDENT：签名绑定 + 等 ack（拒绝/超时即 start 失败）
    RelayIdentPayload ident;
    ident.node_id = node_id_;
    ident.pubkey = SwarmCrypto::bytes_to_hex(cfg_.public_key_der.data(),
                                             cfg_.public_key_der.size());
    ident.nonce = make_challenge_value();
    ident.sig = SwarmCrypto::sign(
        cfg_.private_seed,
        signing_payload(kRelayMethodIdent, ident.nonce,
                        ident_signing_params(ident)));
    if (ident.sig.empty()) {
        relay_shutdown_fd(fd);
        relay_close_fd(fd);
        connected_.store(false);
        return false;
    }
    RelayFrame ident_frame;
    ident_frame.type = kRelayTypeIdent;
    const std::string ident_body = build_ident_payload(ident);
    ident_frame.payload.assign(ident_body.begin(), ident_body.end());
    {
        std::lock_guard<std::mutex> lock(mutex_);
        send_relay_frame(ident_frame);
    }

    worker_ = std::thread([this, fd] { recv_loop(fd); });
    running_.store(true);

    std::unique_lock<std::mutex> lock(mutex_);
    const bool ok = cv_.wait_for(lock, cfg_.ident_timeout,
                                 [this] { return ident_done_ || stop_.load(); });
    lock.unlock();
    if (!ok || !ident_ok_ || stop_.load()) {
        stop();
        return false;
    }
    return true;
}

void SwarmRelayClient::stop() {
    if (!running_.load() && !worker_.joinable()) {
        // 未起线程：仅收口残留状态
        stop_.store(true);
        connected_.store(false);
        return;
    }
    stop_.store(true);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        relay_shutdown_fd(fd_);
    }
    if (worker_.joinable()) worker_.join();
    running_.store(false);
    connected_.store(false);

    std::lock_guard<std::mutex> lock(mutex_);
    fd_ = -1;
    sessions_.clear();
    open_inflight_ = false;
    open_result_.clear();
    open_x25519_priv_.clear();
    ident_done_ = false;
    ident_ok_ = false;
    cv_.notify_all();
}

std::size_t SwarmRelayClient::active_sessions() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t n = 0;
    for (const auto& kv : sessions_) {
        if (kv.second.active) ++n;
    }
    return n;
}

int SwarmRelayClient::connect_once(std::string* error) {
#ifdef _WIN32
    SOCKET raw = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
#else
    int raw = ::socket(AF_INET, SOCK_STREAM, 0);
#endif
    if (raw == kRelayInvalidSocket) {
        if (error) *error = "socket() failed";
        return -1;
    }
    const int fd = static_cast<int>(raw);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(cfg_.port);
    if (::inet_pton(AF_INET, cfg_.host.c_str(), &addr.sin_addr) != 1) {
        if (error) *error = "host is not an IPv4 literal: " + cfg_.host;
        relay_close_fd(fd);
        return -1;
    }

#ifdef _WIN32
    u_long nonblocking = 1;
    ::ioctlsocket(raw, FIONBIO, &nonblocking);
    const int cr = ::connect(raw, reinterpret_cast<sockaddr*>(&addr),
                             sizeof(addr));
    if (cr != 0 && WSAGetLastError() != WSAEWOULDBLOCK) {
#else
    const int flags = ::fcntl(fd, F_GETFL, 0);
    ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    const int cr = ::connect(fd, reinterpret_cast<const sockaddr*>(&addr),
                             sizeof(addr));
    if (cr != 0 && errno != EINPROGRESS) {
#endif
        if (error) *error = "connect failed";
        relay_close_fd(fd);
        return -1;
    }

    pollfd pfd{};
    pfd.fd = fd;
    pfd.events = POLLOUT;
    if (::poll(&pfd, 1, static_cast<int>(cfg_.connect_timeout.count())) != 1) {
        if (error) *error = "connect timeout";
        relay_close_fd(fd);
        return -1;
    }
    int so_error = 0;
    socklen_t slen = sizeof(so_error);
    ::getsockopt(fd, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_error),
                 &slen);
    if (so_error != 0) {
        if (error) *error = "connect error";
        relay_close_fd(fd);
        return -1;
    }

#ifdef _WIN32
    u_long blocking = 0;
    ::ioctlsocket(raw, FIONBIO, &blocking);
#else
    ::fcntl(fd, F_SETFL, flags);
#endif

    std::string req;
    req.reserve(256);
    req += "GET /v1/relay HTTP/1.1\r\n";
    req += "Host: " + cfg_.host + ":" + std::to_string(cfg_.port) + "\r\n";
    req += "Upgrade: websocket\r\n";
    req += "Connection: Upgrade\r\n";
    req += std::string("Sec-WebSocket-Key: ") + kHandshakeKey + "\r\n";
    req += "Sec-WebSocket-Version: 13\r\n";
    if (!cfg_.bearer_token.empty()) {
        req += "Authorization: Bearer " + cfg_.bearer_token + "\r\n";
    }
    req += "\r\n";
    if (!relay_send_all(fd, req.data(), req.size())) {
        if (error) *error = "handshake send failed";
        relay_close_fd(fd);
        return -1;
    }

    std::string resp;
    char buf[512];
    while (resp.find("\r\n\r\n") == std::string::npos &&
           resp.size() < 4096) {
#ifdef _WIN32
        const int n = ::recv(static_cast<SOCKET>(fd), buf, sizeof(buf), 0);
#else
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
#endif
        if (n <= 0) {
            if (error) *error = "handshake response incomplete";
            relay_close_fd(fd);
            return -1;
        }
        resp.append(buf, static_cast<std::size_t>(n));
    }
    if (resp.rfind("HTTP/1.1 101", 0) != 0 &&
        resp.rfind("HTTP/1.0 101", 0) != 0) {
        if (error) *error = "upgrade rejected";
        relay_close_fd(fd);
        return -1;
    }
    return fd;
}

bool SwarmRelayClient::send_ws_frame(std::uint8_t opcode,
                                     const std::string& payload) {
    // 调用方持 mutex_；fd 由 stop() 置 -1 触发失效
    if (fd_ < 0) return false;
    const std::string frame =
        falcon::daemon::rpc::ws_encode_client_frame(opcode, payload);
    return relay_send_all(fd_, frame.data(), frame.size());
}

void SwarmRelayClient::send_relay_frame(const RelayFrame& frame) {
    // 调用方持 mutex_
    const std::vector<std::uint8_t> wire = encode_relay_frame(frame);
    (void)send_ws_frame(falcon::daemon::rpc::WS_OP_BINARY,
                        std::string(wire.begin(), wire.end()));
}

void SwarmRelayClient::recv_loop(int fd) {
    falcon::daemon::rpc::WsFrameParser parser;
    char buf[4096];
    bool open = true;
    while (open && !stop_.load()) {
        pollfd pfd{};
        pfd.fd = fd;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1,
                              static_cast<int>(cfg_.ping_interval.count()));
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (pr == 0) {
            // 保活窗口到：WS ping（服务器回 pong，二进制业务帧不受影响）
            {
                std::lock_guard<std::mutex> lock(mutex_);
                send_ws_frame(falcon::daemon::rpc::WS_OP_PING, "");
            }
            continue;
        }
#ifdef _WIN32
        const int n = ::recv(static_cast<SOCKET>(fd), buf, sizeof(buf), 0);
#else
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
#endif
        if (n <= 0) break;
        parser.feed(buf, static_cast<std::size_t>(n));
        if (parser.error()) break;
        for (const falcon::daemon::rpc::WsFrame& f :
             parser.pop_messages()) {
            switch (f.opcode) {
                case falcon::daemon::rpc::WS_OP_BINARY:
                    handle_binary(f.payload);
                    break;
                case falcon::daemon::rpc::WS_OP_PING:
                    {
                        std::lock_guard<std::mutex> lock(mutex_);
                        send_ws_frame(
                            falcon::daemon::rpc::WS_OP_PONG, f.payload);
                    }
                    break;
                case falcon::daemon::rpc::WS_OP_CLOSE:
                    open = false;
                    break;
                default:
                    break;
            }
            if (!open || stop_.load()) break;
        }
    }

    relay_close_fd(fd);

    // 断连收尾：全部会话按 disconnect 拆除（服务端 unbind 级联同步发生）；
    // closed 回调在锁外派发（回调可能重入本类公有方法）
    std::vector<std::pair<std::string, std::string>> dead;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (fd_ == fd) fd_ = -1;
        connected_.store(false);
        for (const auto& kv : sessions_) {
            dead.emplace_back(kv.first, "disconnect");
        }
        sessions_.clear();
        if (open_inflight_) {
            open_inflight_ = false;
            open_result_.clear();
            open_x25519_priv_.clear();
        }
        if (!ident_done_) {
            ident_done_ = true;
            ident_ok_ = false;
        }
        cv_.notify_all();
    }
    for (const auto& d : dead) {
        if (closed_handler_) closed_handler_(d.first, d.second);
    }
}

void SwarmRelayClient::handle_binary(const std::string& payload) {
    RelayFrame frame;
    if (!decode_relay_frame(reinterpret_cast<const std::uint8_t*>(
                                payload.data()),
                            payload.size(), frame)) {
        return;
    }
    const std::string body(frame.payload.begin(), frame.payload.end());
    switch (frame.type) {
        case kRelayTypeIdent:
            handle_ident_ack(body);
            break;
        case kRelayTypeOffer:
            handle_offer(body);
            break;
        case kRelayTypeOpened:
            handle_opened(body);
            break;
        case kRelayTypeData:
            handle_data(frame);
            break;
        case kRelayTypeClose:
            handle_close(frame);
            break;
        default:
            break;
    }
}

void SwarmRelayClient::handle_ident_ack(const std::string& payload) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (ident_done_) return;
    ident_done_ = true;
    ident_ok_ = parse_ident_ack_payload(payload);
    cv_.notify_all();
}

void SwarmRelayClient::handle_offer(const std::string& payload) {
    const auto p = parse_offer_payload(payload);
    if (!p.has_value()) return;
    // 指纹自洽门：from 必须是 from_pub 的指纹（服务端已验签名，双保险）
    if (fingerprint_from_pubkey_hex(p->from_pub) != p->from) return;
    if (!accept_policy_) return;  // 未设策略 = 全拒（会话静默过期回收）
    OfferInfo info;
    info.sid = p->sid;
    info.from = p->from;
    info.from_pub = p->from_pub;
    info.eph_pub = p->eph_pub;
    if (!accept_policy_(info)) return;

    // 签名 ACCEPT + 立即派生会话密钥（OPENED 回执只做激活）
    SwarmCrypto::X25519KeyPair eph = SwarmCrypto::generate_x25519_keypair();
    if (eph.private_key.empty()) return;
    const std::vector<std::uint8_t> peer_eph =
        SwarmCrypto::hex_to_bytes(p->eph_pub);
    if (peer_eph.size() != 32) return;
    const std::vector<std::uint8_t> shared =
        SwarmCrypto::x25519_derive(eph.private_key, peer_eph);
    if (shared.empty()) return;
    const std::vector<std::uint8_t> key =
        derive_relay_session_key(shared, node_id_, p->from);
    if (key.empty()) return;

    RelayAcceptPayload accept;
    accept.sid = p->sid;
    accept.eph_pub = SwarmCrypto::bytes_to_hex(eph.public_key.data(),
                                               eph.public_key.size());
    accept.nonce = make_challenge_value();
    accept.sig = SwarmCrypto::sign(
        cfg_.private_seed,
        signing_payload(kRelayMethodAccept, accept.nonce,
                        accept_signing_params(accept)));
    if (accept.sig.empty()) return;

    std::lock_guard<std::mutex> lock(mutex_);
    RelaySession session;
    session.sid = p->sid;
    session.initiator = false;
    session.active = false;  // OPENED 回执激活
    session.key = key;
    session.send_dir = kRelayDirAcceptorToInitiator;
    session.recv_dir = kRelayDirInitiatorToAcceptor;
    sessions_[p->sid] = std::move(session);

    RelayFrame frame;
    frame.type = kRelayTypeAccept;
    frame.sid = p->sid;
    const std::string body = build_accept_payload(accept);
    frame.payload.assign(body.begin(), body.end());
    send_relay_frame(frame);
}

void SwarmRelayClient::handle_opened(const std::string& payload) {
    const auto p = parse_opened_payload(payload);
    if (p.has_value()) {
        // 发起端全量形态：验接受端签名 + 指纹，派生密钥，激活并唤醒
        // open_session
        if (fingerprint_from_pubkey_hex(p->to_pub) != p->to) return;
        RelayAcceptPayload check;
        check.sid = p->sid;
        check.eph_pub = p->eph_pub;
        check.nonce = p->nonce;
        if (!SwarmCrypto::verify(
                SwarmCrypto::hex_to_bytes(p->to_pub),
                signing_payload(kRelayMethodAccept, p->nonce,
                                accept_signing_params(check)),
                p->sig)) {
            FALCON_LOG_INFO_STREAM("relay: acceptor signature rejected sid="
                                   << p->sid);
            return;
        }
        const std::vector<std::uint8_t> peer_eph =
            SwarmCrypto::hex_to_bytes(p->eph_pub);
        std::string activated;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!open_inflight_ || open_from_ != p->to) return;
            const std::vector<std::uint8_t> shared =
                SwarmCrypto::x25519_derive(open_x25519_priv_, peer_eph);
            if (shared.empty()) return;
            const std::vector<std::uint8_t> key =
                derive_relay_session_key(shared, node_id_, p->to);
            if (key.empty()) return;

            RelaySession session;
            session.sid = p->sid;
            session.initiator = true;
            session.active = true;
            session.key = key;
            session.send_dir = kRelayDirInitiatorToAcceptor;
            session.recv_dir = kRelayDirAcceptorToInitiator;
            sessions_[p->sid] = std::move(session);
            open_result_ = p->sid;
            open_inflight_ = false;
            open_x25519_priv_.clear();
            activated = p->sid;
            cv_.notify_all();
        }
        if (session_handler_) session_handler_(activated, true);
        return;
    }

    // 接受端极简回执：激活既有会话
    const auto ack = parse_opened_ack_payload(payload);
    if (!ack.has_value()) return;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(*ack);
        if (it == sessions_.end() || it->second.active) return;
        it->second.active = true;
    }
    if (session_handler_) session_handler_(*ack, false);
}

void SwarmRelayClient::handle_data(const RelayFrame& frame) {
    std::string plaintext;
    std::vector<std::pair<std::string, std::string>> dead;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = sessions_.find(frame.sid);
        if (it == sessions_.end() || !it->second.active) return;
        RelaySession& session = it->second;
        const std::vector<std::uint8_t> opened = SwarmCrypto::aes256gcm_open(
            session.key,
            relay_frame_nonce(session.recv_dir, session.recv_counter),
            frame.payload);
        if (opened.empty()) {
            // 计数器连续性/密钥一致性破坏（§3 完整性守卫）→ 本地拆除 +
            // 告知服务端；sid 先拷贝（erase 后引用失效）
            const std::string sid = frame.sid;
            sessions_.erase(sid);
            RelayFrame close_frame;
            close_frame.type = kRelayTypeClose;
            close_frame.sid = sid;
            const std::string body = build_close_payload(
                RelayClosePayload{sid, kRelayCloseReasonBadframe});
            close_frame.payload.assign(body.begin(), body.end());
            send_relay_frame(close_frame);
            dead.emplace_back(sid, "decrypt");
        } else {
            ++session.recv_counter;
            plaintext.assign(opened.begin(), opened.end());
        }
    }
    for (const auto& d : dead) {
        if (closed_handler_) closed_handler_(d.first, d.second);
    }
    if (message_handler_ && !plaintext.empty()) {
        message_handler_(frame.sid, plaintext);
    }
}

void SwarmRelayClient::handle_close(const RelayFrame& frame) {
    const auto p = parse_close_payload(
        std::string(frame.payload.begin(), frame.payload.end()));
    const std::string reason = p.has_value() ? p->reason : "closed";
    std::vector<std::pair<std::string, std::string>> dead;

    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (frame.sid.empty()) {
            // 无 sid 的 CLOSE = IDENT/OPEN 被拒回执（不发通知）
            if (!ident_done_) {
                ident_done_ = true;
                ident_ok_ = false;
                cv_.notify_all();
                return;
            }
            if (open_inflight_) {
                open_inflight_ = false;
                open_result_.clear();
                open_x25519_priv_.clear();
                cv_.notify_all();
            }
            return;
        }
        // 在途 OPEN 被目标离线等场景拒绝：CLOSE{sid} 但会话尚未激活
        if (sessions_.find(frame.sid) == sessions_.end() && open_inflight_) {
            open_inflight_ = false;
            open_result_.clear();
            open_x25519_priv_.clear();
            cv_.notify_all();
            return;
        }
        if (sessions_.erase(frame.sid) > 0) {
            dead.emplace_back(frame.sid, reason);
        }
    }
    for (const auto& d : dead) {
        if (closed_handler_) closed_handler_(d.first, d.second);
    }
}

void SwarmRelayClient::finish_session(const std::string& sid) {
    // 调用方持 mutex_；通知派发由调用方解锁后完成
    sessions_.erase(sid);
}

bool SwarmRelayClient::seal_and_send(RelaySession& session,
                                     const std::string& plaintext) {
    // 调用方持 mutex_
    const std::vector<std::uint8_t> sealed = SwarmCrypto::aes256gcm_seal(
        session.key,
        relay_frame_nonce(session.send_dir, session.send_counter),
        std::vector<std::uint8_t>(plaintext.begin(), plaintext.end()));
    if (sealed.empty()) return false;
    ++session.send_counter;

    RelayFrame frame;
    frame.type = kRelayTypeData;
    frame.sid = session.sid;
    frame.payload = sealed;
    send_relay_frame(frame);
    return true;
}

bool SwarmRelayClient::send(const std::string& sid,
                            const std::string& plaintext) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = sessions_.find(sid);
    if (it == sessions_.end() || !it->second.active || fd_ < 0) {
        return false;
    }
    return seal_and_send(it->second, plaintext);
}

void SwarmRelayClient::close_session(const std::string& sid,
                                     const std::string& reason) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (sessions_.erase(sid) == 0) return;
    RelayFrame frame;
    frame.type = kRelayTypeClose;
    frame.sid = sid;
    const std::string body = build_close_payload(RelayClosePayload{sid, reason});
    frame.payload.assign(body.begin(), body.end());
    send_relay_frame(frame);
}

std::string SwarmRelayClient::open_session_internal(
    const std::string& to_node) {
    SwarmCrypto::X25519KeyPair eph = SwarmCrypto::generate_x25519_keypair();
    if (eph.private_key.empty()) return {};

    RelayOpenPayload open;
    open.to = to_node;
    open.eph_pub = SwarmCrypto::bytes_to_hex(eph.public_key.data(),
                                             eph.public_key.size());
    open.nonce = make_challenge_value();
    open.sig = SwarmCrypto::sign(
        cfg_.private_seed,
        signing_payload(kRelayMethodOpen, open.nonce,
                        open_signing_params(open)));
    if (open.sig.empty()) return {};

    std::unique_lock<std::mutex> lock(mutex_);
    if (open_inflight_) return {};  // 单在途（通道选择器一次一目标）

    RelayFrame frame;
    frame.type = kRelayTypeOpen;
    const std::string body = build_open_payload(open);
    frame.payload.assign(body.begin(), body.end());
    send_relay_frame(frame);

    open_inflight_ = true;
    open_from_ = to_node;
    open_result_.clear();
    open_x25519_priv_ = eph.private_key;

    const bool done = cv_.wait_for(lock, cfg_.open_timeout, [this] {
        return !open_inflight_ || stop_.load();
    });
    if (!done || stop_.load() || open_result_.empty()) {
        open_inflight_ = false;
        open_result_.clear();
        open_x25519_priv_.clear();
        return {};
    }
    return open_result_;
}

std::string SwarmRelayClient::open_session(const std::string& to_node) {
    return open_session_internal(to_node);
}

}  // namespace falcon::swarm
