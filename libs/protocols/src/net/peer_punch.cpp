/**
 * @file peer_punch.cpp
 * @brief UDP hole-punch session facade — implementation
 * @author Falcon Team
 * @date 2026-12-02
 *
 * 平台面：POSIX UDP socket（Linux/macOS）；Windows 走 winsock2，差异
 * 收在 make_udp_hooks 一个工厂里（WSAStartup 用 once-flag，进程级一次）。
 */

#include "falcon/protocols/net/peer_punch.hpp"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <set>
#include <thread>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#pragma comment(lib, "ws2_32.lib")
#else
#include <arpa/inet.h>
#include <netinet/in.h>
// musl 不经 sys/socket.h 传递暴露 select 族（glibc 会）：OpenWrt ipk
// 构建在此缺头报 fd_set/FD_ZERO/'::select' 未声明
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace falcon::net {
namespace {

constexpr char kMagic[4] = {'F', 'P', 'N', '1'};
constexpr std::size_t kSessionIdBytes = 8;
constexpr std::size_t kPayloadBytes = 4 + kSessionIdBytes + 4;

uint64_t parse_session_hex(const std::string& session_id)
{
    // FNV-1a over the FULL session id string: truncating to the first 8
    // bytes would make "session-abc" and "session-other" share an id and
    // cross-talk (caught by PeerPunchTest.ProbePayloadRoundTrip).
    uint64_t v = 1469598103934665603ULL;
    for (char c : session_id) {
        v ^= static_cast<uint64_t>(static_cast<uint8_t>(c));
        v *= 1099511628211ULL;
    }
    return v;
}

std::string session_hex_from_bytes(const uint8_t* p)
{
    std::string s;
    s.reserve(kSessionIdBytes);
    for (std::size_t i = 0; i < kSessionIdBytes; ++i) {
        s += static_cast<char>(p[i]);
    }
    return s;
}
[[maybe_unused]] const auto kSessionHexFromBytesKeep = session_hex_from_bytes;

bool is_routable_candidate(const PunchEndpoint& e)
{
    if (e.port == 0 || e.ip.empty()) {
        return false;
    }
    // Loopback stays a legal candidate: same-host sockets (tests, local
    // relay-free pairing) punch over 127.x; wildcard and link-local do not.
    if (e.ip.rfind("0.", 0) == 0 || e.ip.rfind("169.254.", 0) == 0) {
        return false;
    }
    return true;
}

int now_ms()
{
    return static_cast<int>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

} // namespace

bool operator==(const PunchEndpoint& a, const PunchEndpoint& b)
{
    return a.ip == b.ip && a.port == b.port;
}

std::vector<uint8_t> make_probe_payload(const std::string& session_id, int round)
{
    std::vector<uint8_t> out(kPayloadBytes, 0);
    std::memcpy(out.data(), kMagic, 4);
    const uint64_t sid = parse_session_hex(session_id);
    for (std::size_t i = 0; i < kSessionIdBytes; ++i) {
        out[4 + i] = static_cast<uint8_t>((sid >> (8 * (kSessionIdBytes - 1 - i))) & 0xFF);
    }
    const uint32_t r = static_cast<uint32_t>(round);
    out[4 + kSessionIdBytes + 0] = static_cast<uint8_t>((r >> 24) & 0xFF);
    out[4 + kSessionIdBytes + 1] = static_cast<uint8_t>((r >> 16) & 0xFF);
    out[4 + kSessionIdBytes + 2] = static_cast<uint8_t>((r >> 8) & 0xFF);
    out[4 + kSessionIdBytes + 3] = static_cast<uint8_t>(r & 0xFF);
    return out;
}

bool parse_probe_payload(const std::vector<uint8_t>& payload,
                         const std::string& session_id,
                         int& round_out)
{
    if (payload.size() != kPayloadBytes) {
        return false;
    }
    if (std::memcmp(payload.data(), kMagic, 4) != 0) {
        return false;
    }
    const uint64_t expect = parse_session_hex(session_id);
    uint64_t got = 0;
    for (std::size_t i = 0; i < kSessionIdBytes; ++i) {
        got = (got << 8) | payload[4 + i];
    }
    if (got != expect) {
        return false;
    }
    round_out = (static_cast<int>(payload[12]) << 24)
        | (static_cast<int>(payload[13]) << 16)
        | (static_cast<int>(payload[14]) << 8)
        | static_cast<int>(payload[15]);
    return true;
}

std::vector<PunchEndpoint> normalize_candidates(const std::vector<PunchEndpoint>& in)
{
    std::vector<PunchEndpoint> out;
    std::set<std::pair<std::string, uint16_t>> seen;
    for (const auto& e : in) {
        if (!is_routable_candidate(e)) {
            continue;
        }
        const auto key = std::make_pair(e.ip, e.port);
        if (seen.count(key) > 0) {
            continue;
        }
        seen.insert(key);
        out.push_back(e);
    }
    std::sort(out.begin(), out.end(), [](const PunchEndpoint& a, const PunchEndpoint& b) {
        if (a.ip != b.ip) { return a.ip < b.ip; }
        return a.port < b.port;
    });
    return out;
}

/* ------------------------------------------------------------------ */
/* PunchSession                                                        */
/* ------------------------------------------------------------------ */

struct PunchSession::Impl {
    PunchConfig config;
    std::unique_ptr<ITransportHooks> hooks;
    std::string session_id;

    Impl(PunchConfig c, std::unique_ptr<ITransportHooks> h, std::string sid)
        : config(c), hooks(std::move(h)), session_id(std::move(sid)) {}
};

PunchSession::PunchSession(const PunchConfig& config,
                           std::unique_ptr<ITransportHooks> hooks,
                           std::string session_id)
    : impl_(std::make_unique<Impl>(config, std::move(hooks), std::move(session_id))) {}

PunchSession::PunchSession(PunchSession&& other) noexcept = default;
PunchSession& PunchSession::operator=(PunchSession&& other) noexcept = default;
PunchSession::~PunchSession() = default;

PunchEndpoint PunchSession::local_endpoint() const
{
    return impl_->hooks ? impl_->hooks->local_endpoint() : PunchEndpoint{};
}

PunchResult PunchSession::punch(const std::vector<PunchEndpoint>& peer_candidates)
{
    PunchResult result;
    if (!impl_->hooks) {
        result.outcome = PunchOutcome::kFailed;
        result.error = "no transport";
        return result;
    }
    const std::vector<PunchEndpoint> candidates = normalize_candidates(peer_candidates);
    if (candidates.empty()) {
        result.outcome = PunchOutcome::kFailed;
        result.error = "no routable candidates";
        return result;
    }

    const int start = now_ms();
    const int deadline = start + impl_->config.total_timeout_ms;

    for (int round = 0; round < impl_->config.max_rounds; ++round) {
        result.rounds = round + 1;
        // 收包优先：上一轮/对端先发的探测可能已到——先收后发，同一轮
        // 内打到回包立即成功（iroh 式：谁先见到合法回包谁宣告直连）
        PunchEndpoint from{};
        std::vector<uint8_t> payload;
        while (impl_->hooks->try_recv(from, payload)) {
            int peer_round = -1;
            if (parse_probe_payload(payload, impl_->session_id, peer_round)) {
                // 回包爆发：对端可能还没见过我方探测（其 recv 先于我方
                // send），立即沿同一路径回发几个探测再宣告成功——否则
                // 先收敛的一端退出后，对端永远收不到探测而饿死
                // （测试 TwoSessionsPunchThroughNatFabric 抓到）。
                for (int r = 0; r < impl_->config.probes_per_candidate + 2; ++r) {
                    if (impl_->hooks->send_to(from,
                            make_probe_payload(impl_->session_id, peer_round))) {
                        result.probes_sent += 1;
                    }
                }
                result.outcome = PunchOutcome::kDirect;
                result.remote = from;
                result.local_reflected = impl_->hooks->local_endpoint();
                return result;
            }
            // 非 本会话 的包（含对端早期乱序包）静默丢弃
            if (now_ms() > deadline) {
                break;
            }
        }

        for (const auto& candidate : candidates) {
            for (int p = 0; p < impl_->config.probes_per_candidate; ++p) {
                const std::vector<uint8_t> round_probe =
                    make_probe_payload(impl_->session_id, round);
                if (impl_->hooks->send_to(candidate, round_probe)) {
                    result.probes_sent += 1;
                }
            }
        }

        if (now_ms() > deadline) {
            break;
        }
        // 轮间隔内继续收包（探测在途时段是回包高发窗）
        const int wake = now_ms() + impl_->config.round_interval_ms;
        while (now_ms() < wake && now_ms() < deadline) {
            if (impl_->hooks->try_recv(from, payload)) {
                int peer_round = -1;
                if (parse_probe_payload(payload, impl_->session_id, peer_round)) {
                    // 回包爆发（同上：对端可能尚未见过我方探测）
                    for (int r = 0; r < impl_->config.probes_per_candidate + 2; ++r) {
                        if (impl_->hooks->send_to(from,
                                make_probe_payload(impl_->session_id, peer_round))) {
                            result.probes_sent += 1;
                        }
                    }
                    result.outcome = PunchOutcome::kDirect;
                    result.remote = from;
                    result.local_reflected = impl_->hooks->local_endpoint();
                    return result;
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
        }
        if (now_ms() > deadline) {
            break;
        }
    }

    result.outcome = PunchOutcome::kFailed;
    result.error = "punch timeout after " + std::to_string(result.rounds) + " rounds, "
        + std::to_string(result.probes_sent) + " probes";
    return result;
}

std::optional<PunchEndpoint> map_local_port_for_punch(PortMapper& mapper,
                                                      uint16_t local_port,
                                                      PortMapping& lease)
{
    PortMappingRequest req;
    req.internal_port = local_port;
    // 期望外部端口 0 = 退化为本端口（aria2 姿态；头注释同款）。
    // 显式置 0 防调用方残留值经 lease 透传。
    req.external_port = 0;
    req.protocol = PortMappingProtocol::kUdp;
    req.description = "falcon punch";
    lease = mapper.add(req);
    if (!lease.valid()) {
        return std::nullopt;
    }
    if (lease.external_ip().empty() || lease.external_port() == 0) {
        // 网关没报告外部地址/端口：候选不完整（打洞无从寻址），
        // 当场释放这条无用映射，不留悬挂租约
        lease.release();
        return std::nullopt;
    }
    return PunchEndpoint{lease.external_ip(), lease.external_port()};
}

/* ------------------------------------------------------------------ */
/* 生产 UDP hooks                                                      */
/* ------------------------------------------------------------------ */

namespace {

struct SockaddrIn {
    sockaddr_in addr{};
    PunchEndpoint ep;
};

bool to_sockaddr(const PunchEndpoint& e, sockaddr_in& out)
{
    std::memset(&out, 0, sizeof(out));
    out.sin_family = AF_INET;
    out.sin_port = htons(e.port);
    return inet_pton(AF_INET, e.ip.c_str(), &out.sin_addr) == 1;
}

class UdpHooks final : public ITransportHooks {
public:
    UdpHooks(int fd, const PunchEndpoint& local) : fd_(fd), local_(local) {}
    ~UdpHooks() override
    {
        if (fd_ >= 0) {
#if defined(_WIN32)
            closesocket(fd_);
#else
            ::close(fd_);
#endif
        }
    }

    bool send_to(const PunchEndpoint& to, const std::vector<uint8_t>& payload) override
    {
        sockaddr_in sa{};
        if (!to_sockaddr(to, sa)) {
            return false;
        }
        const auto n = ::sendto(fd_,
            reinterpret_cast<const char*>(payload.data()),
            static_cast<std::size_t>(payload.size()), 0,
            reinterpret_cast<const sockaddr*>(&sa),
            static_cast<socklen_t>(sizeof(sa)));
        return n == static_cast<int>(payload.size());
    }

    bool try_recv(PunchEndpoint& from, std::vector<uint8_t>& payload) override
    {
        // 非阻塞语义用零超时 select 实现而非 MSG_DONTWAIT：WinSock 没有
        // per-call 的 MSG_DONTWAIT（MSVC C2065 实证），socket 级 FIONBIO
        // 又会改变 send_to 的行为；select 两平台语义一致
#if defined(_WIN32)
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(static_cast<SOCKET>(fd_), &rfds);
        timeval tv{0, 0};
        if (::select(0, &rfds, nullptr, nullptr, &tv) <= 0) {
            return false;
        }
#else
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd_, &rfds);
        timeval tv{0, 0};
        if (::select(fd_ + 1, &rfds, nullptr, nullptr, &tv) <= 0) {
            return false;
        }
#endif
        sockaddr_in sa{};
#if defined(_WIN32)
        int slen = static_cast<int>(sizeof(sa));
#else
        socklen_t slen = sizeof(sa);
#endif
        std::vector<char> buf(1500);
        const auto n = ::recvfrom(fd_, buf.data(),
                                  static_cast<size_t>(buf.size()),
                                  0, reinterpret_cast<sockaddr*>(&sa), &slen);
        if (n <= 0) {
            return false;
        }
        char ip[INET_ADDRSTRLEN] = {0};
        inet_ntop(AF_INET, &sa.sin_addr, ip, sizeof(ip));
        from.ip = ip;
        from.port = ntohs(sa.sin_port);
        payload.assign(buf.begin(), buf.begin() + n);
        return true;
    }

    PunchEndpoint local_endpoint() const override { return local_; }

private:
    int fd_;
    PunchEndpoint local_;
};

} // namespace

std::unique_ptr<ITransportHooks> make_udp_hooks(const std::string& bind_ip, uint16_t bind_port)
{
#if defined(_WIN32)
    static bool wsa_ready = false;
    if (!wsa_ready) {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            return nullptr;
        }
        wsa_ready = true;
    }
#endif
    const int fd = static_cast<int>(::socket(AF_INET, SOCK_DGRAM, 0));
    if (fd < 0) {
        return nullptr;
    }
    sockaddr_in sa{};
    std::memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(bind_port);
    sa.sin_addr.s_addr = bind_ip.empty()
        ? htonl(INADDR_ANY)
        : (inet_pton(AF_INET, bind_ip.c_str(), &sa.sin_addr) == 1
               ? sa.sin_addr.s_addr
               : htonl(INADDR_ANY));
    if (::bind(fd, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
#if defined(_WIN32)
        closesocket(fd);
#else
        ::close(fd);
#endif
        return nullptr;
    }
    sockaddr_in actual{};
    socklen_t alen = sizeof(actual);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&actual), &alen) != 0) {
#if defined(_WIN32)
        closesocket(fd);
#else
        ::close(fd);
#endif
        return nullptr;
    }
    char ip[INET_ADDRSTRLEN] = {0};
    inet_ntop(AF_INET, &actual.sin_addr, ip, sizeof(ip));
    PunchEndpoint local;
    local.ip = ip;
    local.port = ntohs(actual.sin_port);
    return std::make_unique<UdpHooks>(fd, local);
}

} // namespace falcon::net
