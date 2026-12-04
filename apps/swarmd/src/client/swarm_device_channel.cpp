// ============================================================================
// SwarmDeviceChannel 实现（见头注释）
// ============================================================================

#include "swarm_device_channel.hpp"

#include "../common/swarm_crypto.hpp"
#include "../common/swarm_relay_proto.hpp"

#include <cerrno>
#include <cstring>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
#define poll WSAPoll
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

namespace falcon::swarm {

namespace {

// recv/send 返回宽度随平台：POSIX 为 ssize_t，WinSock 为 int（MSVC 无
// ssize_t——swarm_relay_endpoint.cpp 同款别名）
using recv_send_size_t =
#ifdef _WIN32
    int;
#else
    ssize_t;
#endif

constexpr char kProbeByte = 'P';  // 探活数据报（对端回声原样返回）

// 直连数据报线形态：u64be counter || ct||tag（计数随帧携带——UDP 间隙
// 容忍的接收策略需要显式计数；AEAD nonce 由方向标签 + 计数唯一化）
void put_u64be(std::string& out, std::uint64_t v) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<char>(
            static_cast<std::uint8_t>((v >> shift) & 0xFF)));
    }
}

std::uint64_t get_u64be(const std::string& data) {
    std::uint64_t v = 0;
    for (int i = 0; i < 8; ++i) {
        v = (v << 8) | static_cast<std::uint8_t>(data[static_cast<std::size_t>(i)]);
    }
    return v;
}

constexpr std::size_t kDirectFrameMin = 8 + 16;  // counter + GCM tag

}  // namespace

SwarmDeviceChannel::SwarmDeviceChannel(SwarmRelayClient& relay, Config cfg)
    : relay_(relay), cfg_(std::move(cfg)) {}

SwarmDeviceChannel::~SwarmDeviceChannel() { stop(); }

void SwarmDeviceChannel::set_message_handler(MessageHandler handler) {
    message_handler_ = std::move(handler);
}

bool SwarmDeviceChannel::using_relay() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return using_relay_;
}

bool SwarmDeviceChannel::direct_up() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return direct_up_ && !direct_blocked_;
}

std::string SwarmDeviceChannel::active_sid() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return sid_;
}

void SwarmDeviceChannel::set_direct_peer(const std::string& host,
                                         std::uint16_t port) {
    std::lock_guard<std::mutex> lock(mutex_);
    direct_host_ = host;
    direct_port_ = port;
    direct_peer_set_ = !host.empty() && port != 0;
}

void SwarmDeviceChannel::block_direct() {
    // NAT drop 模拟：出站探活/数据停发，入站数据报一并丢弃（全阻断，
    // PeerPunch 模拟 NAT 同款语义）
    std::lock_guard<std::mutex> lock(mutex_);
    direct_blocked_ = true;
    direct_up_ = false;
    direct_fail_streak_ = 0;
    probe_pending_ = false;
}

void SwarmDeviceChannel::unblock_direct() {
    std::lock_guard<std::mutex> lock(mutex_);
    direct_blocked_ = false;
    direct_fail_streak_ = 0;
}

bool SwarmDeviceChannel::start() {
    if (running_.load()) return true;
    if (cfg_.peer_node_id.empty()) return false;

#ifdef _WIN32
    WSADATA wsa{};
    (void)WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET raw = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
#else
    int raw = ::socket(AF_INET, SOCK_DGRAM, 0);
#endif
    if (raw < 0) return false;
    udp_fd_ = static_cast<int>(raw);

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons(cfg_.direct_listen_port);
    if (::bind(udp_fd_, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) !=
        0) {
#ifdef _WIN32
        ::closesocket(static_cast<SOCKET>(udp_fd_));
#else
        ::close(udp_fd_);
#endif
        udp_fd_ = -1;
        return false;
    }

    // 探活/直连读的是成员而非 cfg_（对端学习会改写它们）——start 时用
    // 配置播种一次，缺省候选（被动端等学习）保持 unset
    {
        std::lock_guard<std::mutex> lock(mutex_);
        direct_host_ = cfg_.direct_host;
        direct_port_ = cfg_.direct_port;
        direct_peer_set_ =
            !cfg_.direct_host.empty() && cfg_.direct_port != 0;
    }

    // 挂接 relay 客户端回调（通道独占这些槽位）
    relay_.set_accept_policy([this](const SwarmRelayClient::OfferInfo& offer) {
        return offer.from == cfg_.peer_node_id;
    });
    relay_.set_session_handler(
        [this](const std::string& sid, bool initiator) {
            on_session_active(sid, initiator);
        });
    relay_.set_closed_handler([this](const std::string& sid,
                                     const std::string& reason) {
        on_session_closed(sid, reason);
    });
    relay_.set_message_handler([this](const std::string& sid,
                                      const std::string& plaintext) {
        (void)sid;
        on_message(sid, plaintext);
    });

    stop_.store(false);
    worker_ = std::thread([this] { run_loop(); });
    running_.store(true);

    if (cfg_.initiate) {
        // 首会话同步建立（首包发送需要密钥就位）；失败不判死——
        // send 失败与探活切换都会重建
        (void)ensure_session();
    }
    return true;
}

void SwarmDeviceChannel::stop() {
    if (!running_.load()) return;
    stop_.store(true);
    // 先 shutdown 唤醒 poll，join 之后才 close——fd 关闭不与工作线程/
    // 调用方线程的 sendto 竞争（防 fd 复用误投）
    if (udp_fd_ >= 0) {
#ifdef _WIN32
        ::shutdown(static_cast<SOCKET>(udp_fd_), SD_BOTH);
#else
        ::shutdown(udp_fd_, SHUT_RDWR);
#endif
    }
    if (worker_.joinable()) worker_.join();
    if (udp_fd_ >= 0) {
#ifdef _WIN32
        ::closesocket(static_cast<SOCKET>(udp_fd_));
#else
        ::close(udp_fd_);
#endif
        udp_fd_ = -1;
    }
    running_.store(false);
}

void SwarmDeviceChannel::on_session_active(const std::string& sid,
                                           bool initiator) {
    std::lock_guard<std::mutex> lock(mutex_);
    sid_ = sid;
    key_ = relay_.session_key(sid);
    send_dir_ = initiator ? kRelayDirInitiatorToAcceptor
                          : kRelayDirAcceptorToInitiator;
    recv_dir_ = initiator ? kRelayDirAcceptorToInitiator
                          : kRelayDirInitiatorToAcceptor;
}

void SwarmDeviceChannel::on_session_closed(const std::string& sid,
                                           const std::string& reason) {
    // 密钥保留（直连数据流继续有效）；会话标记清空——切 relay 时重开
    (void)reason;
    std::lock_guard<std::mutex> lock(mutex_);
    if (sid_ == sid) sid_.clear();
}

void SwarmDeviceChannel::on_message(const std::string& sid,
                                    const std::string& plaintext) {
    (void)sid;
    // relay 客户端 worker 线程内、通道锁外派发（回调可重入 send）
    if (message_handler_) message_handler_(plaintext);
}

bool SwarmDeviceChannel::ensure_session() {
    // worker 或调用方线程内调用；会话已激活则直接真
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!sid_.empty()) return true;
    }
    if (!cfg_.initiate) {
        // 接受侧等 OFFER 到达（策略回调已挂）；探活失败也只等
        return false;
    }
    // 阻塞限时（SwarmRelayClient::Config::open_timeout）；worker 与
    // send 调用方都可进
    const std::string sid = relay_.open_session(cfg_.peer_node_id);
    return !sid.empty();
}

bool SwarmDeviceChannel::direct_probe_able_locked() {
    // 调用方持 mutex_
    return direct_peer_set_ && !direct_blocked_;
}

void SwarmDeviceChannel::run_loop() {
    std::string datagram(65536, '\0');
    auto next_probe = std::chrono::steady_clock::now();
    // 探活超时必须短于间隔（否则超时判定永不触发）；防御性取 min
    const int probe_wait_ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::min(cfg_.probe_timeout, cfg_.probe_interval))
            .count());
    const int idle_wait_ms = static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            cfg_.probe_interval)
            .count());

    while (!stop_.load()) {
        // ---- 探活调度 ----
        bool send_probe = false;
        sockaddr_in peer{};
        if (std::chrono::steady_clock::now() >= next_probe) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (direct_probe_able_locked()) {
                peer.sin_family = AF_INET;
                peer.sin_port = htons(direct_port_);
                if (::inet_pton(AF_INET, direct_host_.c_str(),
                                &peer.sin_addr) == 1) {
                    send_probe = true;
                    probe_pending_ = true;
                }
            }
            next_probe = std::chrono::steady_clock::now() +
                         cfg_.probe_interval;
        }
        if (send_probe && udp_fd_ >= 0) {
            (void)::sendto(udp_fd_, &kProbeByte, 1, 0,
                           reinterpret_cast<const sockaddr*>(&peer),
                           static_cast<socklen_t>(sizeof(peer)));
        }

        pollfd pfd{};
        pfd.fd = udp_fd_;
        pfd.events = POLLIN;
        const int pr = ::poll(&pfd, 1, probe_pending_probe_wait(probe_wait_ms,
                                                               idle_wait_ms));
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }

        if (pr == 0) {
            // 超时：在途探活无回声 → 失败计数；达阈值切 relay 并重建会话
            bool switched = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (probe_pending_) {
                    probe_pending_ = false;
                    if (direct_peer_set_ && !direct_blocked_) {
                        ++direct_fail_streak_;
                        if (direct_fail_streak_ >= cfg_.fail_threshold) {
                            direct_up_ = false;
                            using_relay_ = true;
                            switched = true;
                        }
                    }
                }
            }
            if (switched && cfg_.initiate) (void)ensure_session();
            continue;
        }

        sockaddr_in from{};
        socklen_t from_len = sizeof(from);
        const recv_send_size_t n = ::recvfrom(
            udp_fd_, datagram.data(), datagram.size(), 0,
            reinterpret_cast<sockaddr*>(&from), &from_len);
        if (n <= 0) break;  // stop() shutdown 落此

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (direct_blocked_) continue;  // NAT drop 缝：入站同样丢弃
            // 对端地址学习：直连候选未显式设置时，首个入站数据报的源地址
            // 即对端直连地址（ICE 洞穿后的常规形态；被动端由此获得回发
            // 目标——探活回声与直连数据都依赖它）
            if (!direct_peer_set_) {
                char ip[INET_ADDRSTRLEN] = {0};
                if (::inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip)) !=
                    nullptr) {
                    direct_host_ = ip;
                    direct_port_ = ntohs(from.sin_port);
                    direct_peer_set_ = true;
                }
            }
        }

        if (n == 1 && datagram[0] == kProbeByte) {
            bool was_pending = false;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                was_pending = probe_pending_;
                probe_pending_ = false;
            }
            if (was_pending) {
                // 本端探活的回声 → 直连恢复/保持
                handle_probe_reply();
            } else {
                // 对端探活：原样回声（不作为本端探活结论；不回声会
                // 让对端把健康直连误判失败）
                (void)::sendto(udp_fd_, &kProbeByte, 1, 0,
                               reinterpret_cast<const sockaddr*>(&from),
                               from_len);
            }
            continue;
        }
        if (static_cast<std::size_t>(n) >= kDirectFrameMin) {
            handle_datagram(datagram.substr(0, static_cast<std::size_t>(n)));
        }
    }
}

int SwarmDeviceChannel::probe_pending_probe_wait(int probe_wait_ms,
                                                 int idle_wait_ms) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return probe_pending_ ? probe_wait_ms : idle_wait_ms;
}

bool SwarmDeviceChannel::send(const std::string& plaintext) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        // 直连健康优先（候选在位、未阻断、最近探活成功）
        if (direct_probe_able_locked() && direct_up_) {
            if (send_direct_locked(plaintext)) return true;
        }
    }
    // relay 兜底（会话不在则 initiate 侧重建一次再试）
    const std::string current = active_sid();
    if (!current.empty() && relay_.send(current, plaintext)) {
        // 数据面真值：本次实际走了 relay（全阻断下探活无从失败，
        // 形态标志只能由发送路径声明）
        std::lock_guard<std::mutex> lock(mutex_);
        using_relay_ = true;
        return true;
    }
    if (cfg_.initiate && ensure_session()) {
        const std::string renewed = active_sid();
        if (!renewed.empty() && relay_.send(renewed, plaintext)) {
            std::lock_guard<std::mutex> lock(mutex_);
            using_relay_ = true;
            return true;
        }
    }
    return false;
}

bool SwarmDeviceChannel::send_direct_locked(const std::string& plaintext) {
    // 调用方持 mutex_；密钥/方向就位才可直连发（首会话未建立时回落 relay）
    if (key_.empty() || udp_fd_ < 0) return false;
    const std::vector<std::uint8_t> sealed = SwarmCrypto::aes256gcm_seal(
        key_, relay_frame_nonce(send_dir_, direct_send_counter_),
        std::vector<std::uint8_t>(plaintext.begin(), plaintext.end()));
    if (sealed.empty()) return false;
    ++direct_send_counter_;

    std::string wire;
    wire.reserve(8 + sealed.size());
    put_u64be(wire, direct_send_counter_ - 1);
    wire.append(sealed.begin(), sealed.end());

    sockaddr_in peer{};
    peer.sin_family = AF_INET;
    peer.sin_port = htons(direct_port_);
    if (::inet_pton(AF_INET, direct_host_.c_str(), &peer.sin_addr) != 1) {
        return false;
    }
    const recv_send_size_t n = ::sendto(
        udp_fd_, wire.data(), static_cast<std::size_t>(wire.size()), 0,
        reinterpret_cast<const sockaddr*>(&peer),
        static_cast<socklen_t>(sizeof(peer)));
    return n == static_cast<recv_send_size_t>(wire.size());
}

void SwarmDeviceChannel::handle_probe_reply() {
    // 直连探活恢复/保持：失败链清零、切回直连；relay 会话不再发数据，
    // 由服务端空闲超时回收（验收③），密钥在本端保留
    std::lock_guard<std::mutex> lock(mutex_);
    direct_fail_streak_ = 0;
    direct_up_ = true;
    using_relay_ = false;
}

void SwarmDeviceChannel::handle_datagram(const std::string& data) {
    if (data.size() < kDirectFrameMin) return;
    const std::uint64_t counter = get_u64be(data);
    std::string plaintext;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (direct_blocked_) return;  // NAT drop 缝
        if (key_.empty()) return;
        // UDP 间隙容忍：只拒倒序/重放（counter 须严格大于已见最大值）
        if (counter <= direct_recv_high_) return;
        const std::vector<std::uint8_t> opened = SwarmCrypto::aes256gcm_open(
            key_, relay_frame_nonce(recv_dir_, counter),
            std::vector<std::uint8_t>(data.begin() + 8, data.end()));
        if (opened.empty()) return;  // 错密钥/损坏帧：丢弃（数据报语义）
        direct_recv_high_ = counter;
        plaintext.assign(opened.begin(), opened.end());
    }
    if (message_handler_) message_handler_(plaintext);
}

}  // namespace falcon::swarm
