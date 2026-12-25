/**
 * @file device_connection_service.cpp
 * @brief 设备连接状态服务实现（todo DDC-005a）——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-04
 */

#include "rpc/device_connection_service.hpp"

#include "rpc/pairing_service.hpp"

#include <falcon/connects/nat.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <random>
#include <stdexcept>
#include <utility>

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
// musl 不经 sys/socket.h 传递暴露 select 族（glibc 会）：与 peer_punch
// 同款头集，OpenWrt ipk 构建曾在此缺头报 fd_set/'::select' 未声明
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>
#endif

#include <cstring>

namespace falcon::daemon::rpc {
namespace {

using json = nlohmann::json;

RpcDispatchFailure error(int code, const std::string& message) {
    return {code, message};
}

const json* first_param(const json& params) {
    if (!params.is_array() || params.empty()) return nullptr;
    return &params[0];
}

std::string param_string(const json& params, std::size_t index) {
    if (!params.is_array() || params.size() <= index ||
        !params[index].is_string()) {
        return {};
    }
    return params[index].get<std::string>();
}

#if defined(_WIN32)
using socket_t = SOCKET;
constexpr socket_t kInvalidSocket = INVALID_SOCKET;
void close_socket(socket_t fd) { ::closesocket(fd); }
#else
using socket_t = int;
constexpr socket_t kInvalidSocket = -1;
void close_socket(socket_t fd) { ::close(fd); }
#endif

/// 单发 UDP 回声探活：随机令牌 → 对端 → select 等回声 → 逐字节比对。
/// 未连接 socket（无 SIGPIPE 面）；返回 false 并填 reason 供状态行记录。
bool udp_echo_probe(const std::string& host, std::uint16_t port,
                    int timeout_ms, std::string& reason) {
#if defined(_WIN32)
    static bool wsa_ready = false;
    if (!wsa_ready) {
        WSADATA data{};
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            reason = "wsastartup failed";
            return false;
        }
        wsa_ready = true;
    }
#endif
    const socket_t fd = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (fd == kInvalidSocket) {
        reason = "socket failed";
        return false;
    }

    sockaddr_in sa{};
    std::memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(port);
    if (host.empty() || ::inet_pton(AF_INET, host.c_str(), &sa.sin_addr) != 1) {
        close_socket(fd);
        reason = "bad host";
        return false;
    }

    // 16 字节随机令牌：既识别回声属于本次探测，也防对端回放旧回声
    std::random_device rd;
    std::array<uint8_t, 16> token{};
    for (auto& b : token) {
        b = static_cast<uint8_t>(rd() & 0xff);
    }
    const auto sent = ::sendto(fd, reinterpret_cast<const char*>(token.data()),
                               static_cast<int>(token.size()), 0,
                               reinterpret_cast<const sockaddr*>(&sa),
                               sizeof(sa));
    if (sent != static_cast<int>(token.size())) {
        close_socket(fd);
        reason = "sendto failed";
        return false;
    }

    // select 等回声（两平台语义一致；MSVC 无 per-call MSG_DONTWAIT，
    // socket 级 FIONBIO 会连累 send_to——peer_punch 同款结论）
    fd_set rfds;
    FD_ZERO(&rfds);
#if defined(_WIN32)
    FD_SET(fd, &rfds);
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    const int ready = ::select(0, &rfds, nullptr, nullptr, &tv);
#else
    FD_SET(fd, &rfds);
    timeval tv{timeout_ms / 1000, (timeout_ms % 1000) * 1000};
    const int ready = ::select(fd + 1, &rfds, nullptr, nullptr, &tv);
#endif
    if (ready <= 0) {
        close_socket(fd);
        reason = ready == 0 ? "echo timeout" : "select failed";
        return false;
    }

    std::array<char, 2048> buf{};
    sockaddr_in from{};
#if defined(_WIN32)
    int flen = static_cast<int>(sizeof(from));
#else
    socklen_t flen = sizeof(from);
#endif
    const auto n = ::recvfrom(fd, buf.data(), static_cast<int>(buf.size()), 0,
                              reinterpret_cast<sockaddr*>(&from), &flen);
    close_socket(fd);
    if (n < 0) {
        // Winsock 把 ICMP "port unreachable" 报成可读（select 返回就绪），
        // recvfrom 随即失败；失败意味着对端不可达，与超时同义，不能算
        // "echo mismatch"——POSIX 下同一端点状态本就落到 timeout。
        reason = "echo timeout";
        return false;
    }
    if (n != static_cast<int>(token.size()) ||
        std::memcmp(buf.data(), token.data(), token.size()) != 0) {
        reason = "echo mismatch";
        return false;
    }
    reason = "udp echo ok";
    return true;
}

} // namespace

DeviceConnectionService::DeviceConnectionService(
    std::function<std::int64_t()> now, int stale_seconds,
    int probe_timeout_ms)
    : now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<
                                std::chrono::seconds>(
                         std::chrono::system_clock::now()
                             .time_since_epoch())
                         .count();
                 }),
      stale_seconds_(stale_seconds > 0 ? stale_seconds : 30),
      probe_timeout_ms_(probe_timeout_ms > 0 ? probe_timeout_ms : 700) {}

DeviceConnectionService::~DeviceConnectionService() = default;

void DeviceConnectionService::set_pairing_service(PairingService* service) {
    std::lock_guard<std::mutex> lock(mutex_);
    pairing_ = service;
}

void DeviceConnectionService::set_rpc_probe(RpcProbe probe) {
    std::lock_guard<std::mutex> lock(mutex_);
    rpc_probe_ = std::move(probe);
}

void DeviceConnectionService::sync_devices_locked() {
    if (!pairing_) return;
    const std::vector<PairedDevice> devices = pairing_->devices();
    // 台账移除的设备不再出现；新增的以 offline 起步（现存状态行保留）
    std::map<std::string, Entry> next;
    for (const auto& d : devices) {
        auto it = entries_.find(d.id);
        if (it != entries_.end()) {
            it->second.name = d.name;
            it->second.endpoint = d.endpoint;  // 台账寻址随行刷新
            next[d.id] = it->second;
        } else {
            Entry e;
            e.id = d.id;
            e.name = d.name;
            e.endpoint = d.endpoint;
            e.last_change_at = now_();
            next[d.id] = e;
        }
    }
    entries_ = std::move(next);
}

void DeviceConnectionService::apply_locked(const std::string& device_id,
                                           const ChannelObservation& observation,
                                           const std::string& name) {
    Entry& e = entries_[device_id];
    e.id = device_id;
    if (!name.empty()) e.name = name;

    std::string state = "offline";
    std::string path;
    if (observation.reachable) {
        if (observation.direct_up) {
            state = "online";
            path = "direct";
        } else if (observation.using_relay) {
            state = "online";
            path = "relay";
        }
        // 可达但两条路径皆无：渠道层没有可声明的路径，按断开记
    }
    const std::int64_t at = observation.at > 0 ? observation.at : now_();
    if (state == "online") {
        e.last_seen = std::max(e.last_seen, at);
    }
    if (state != e.state || path != e.path) {
        e.state = state;
        e.path = path;
        e.last_change_at = at;
    }
    if (!observation.detail.empty()) {
        e.detail = observation.detail;
    }
}

void DeviceConnectionService::sweep_locked(std::int64_t now) {
    for (auto& [id, e] : entries_) {
        if (e.state != "online") continue;
        if (now - e.last_seen > stale_seconds_) {
            e.state = "offline";
            e.path.clear();
            e.last_change_at = now;
            e.detail = "timeout";
        }
    }
}

nlohmann::json DeviceConnectionService::entry_to_json(const Entry& e,
                                                      std::int64_t now) {
    json out{{"id", e.id},
             {"name", e.name},
             {"state", e.state},
             {"path", e.path},
             {"last_seen", e.last_seen},
             {"last_change_at", e.last_change_at},
             {"seconds_since_seen",
              e.last_seen > 0 ? std::max<std::int64_t>(0, now - e.last_seen)
                              : -1},
             {"detail", e.detail},
             {"endpoint", e.endpoint}};
    return out;
}

void DeviceConnectionService::report_channel(
    const std::string& device_id, const ChannelObservation& observation) {
    if (device_id.empty()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    sync_devices_locked();
    // 台账未知的设备也收观察（上报先于台账落盘的竞态窗口），状态机照走
    apply_locked(device_id, observation, {});
    sweep_locked(now_());
}

void DeviceConnectionService::report_channel_batch(
    const std::vector<std::pair<std::string, ChannelObservation>>& batch) {
    std::lock_guard<std::mutex> lock(mutex_);
    sync_devices_locked();
    const std::int64_t now = now_();
    for (const auto& [id, obs] : batch) {
        if (id.empty()) continue;
        apply_locked(id, obs, {});
    }
    sweep_locked(now);
}

RpcDispatchOutcome DeviceConnectionService::connection_status(
    const json& params) {
    const std::string filter = param_string(params, 0);

    std::lock_guard<std::mutex> lock(mutex_);
    sync_devices_locked();
    sweep_locked(now_());

    json rows = json::array();
    json summary{{"online", 0}, {"direct", 0}, {"relay", 0}, {"offline", 0}};
    const std::int64_t now = now_();
    for (const auto& [id, e] : entries_) {
        if (!filter.empty() && id != filter) continue;
        rows.push_back(entry_to_json(e, now));
        if (e.state == "online") {
            summary["online"] = summary["online"].get<int>() + 1;
            if (e.path == "direct") {
                summary["direct"] = summary["direct"].get<int>() + 1;
            } else if (e.path == "relay") {
                summary["relay"] = summary["relay"].get<int>() + 1;
            }
        } else {
            summary["offline"] = summary["offline"].get<int>() + 1;
        }
    }
    if (!filter.empty() && rows.empty()) {
        return error(-32000, "Unknown device: " + filter);
    }
    json result{{"devices", rows}, {"summary", summary}};
    return result;
}

RpcDispatchOutcome DeviceConnectionService::probe_device(const json& params) {
    const std::string id = param_string(params, 0);
    const std::string host = param_string(params, 1);
    const std::string port_str = param_string(params, 2);
    if (id.empty() || host.empty() || port_str.empty()) {
        return error(-32602,
                     "Invalid params: need device id, host and port");
    }
    unsigned long port = 0;
    try {
        std::size_t consumed = 0;
        port = std::stoul(port_str, &consumed);
        if (consumed != port_str.size()) throw std::invalid_argument("tail");
    } catch (const std::exception&) {
        return error(-32602, "Invalid params: port must be a number");
    }
    if (port == 0 || port > 65535) {
        return error(-32602, "Invalid params: port out of range");
    }

    std::string name;
    bool relay_in_place = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sync_devices_locked();
        const auto it = entries_.find(id);
        if (it == entries_.end()) {
            return error(-32000, "Unknown device: " + id);
        }
        name = it->second.name;
        relay_in_place = it->second.path == "relay";
    }

    // 网络 I/O 在锁外：探活最长等 probe_timeout_ms_，不得占住状态表。
    // DLC-107c: direct-first / relay-fallback decision goes through the
    // connects NatFallbackConnector instead of ad-hoc branching.
    std::string reason;
    const bool direct_ok = udp_echo_probe(host, static_cast<std::uint16_t>(port),
                                          probe_timeout_ms_, reason);
    falcon::connects::NatFallbackConnector connector(
        falcon::connects::TransportEndpoint{
            falcon::connects::TransportKind::kDirect,
            host + ":" + port_str,
            [&] {
                return direct_ok
                    ? falcon::connects::ProbeResult{true, "udp echo ok"}
                    : falcon::connects::ProbeResult{false, reason};
            },
            [](const std::vector<std::uint8_t>&) { return true; }},
        falcon::connects::TransportEndpoint{
            falcon::connects::TransportKind::kRelay,
            "relay",
            [relay_in_place] {
                return relay_in_place
                    ? falcon::connects::ProbeResult{true, "relay channel in place"}
                    : falcon::connects::ProbeResult{false, "no relay channel"};
            },
            [](const std::vector<std::uint8_t>&) { return true; }});
    const auto delivery = connector.send_once({});

    ChannelObservation obs;
    obs.direct_up = delivery.delivered
        && delivery.transport == falcon::connects::TransportKind::kDirect;
    obs.reachable = delivery.delivered;
    obs.using_relay = delivery.delivered
        && delivery.transport == falcon::connects::TransportKind::kRelay;
    obs.at = now_();
    obs.detail = obs.direct_up ? "udp echo ok" : reason;
    std::lock_guard<std::mutex> lock(mutex_);
    sync_devices_locked();
    const auto it = entries_.find(id);
    if (it == entries_.end()) {
        // 探活期间台账移除了该设备：观察无处安放，如实回未知
        return error(-32000, "Unknown device: " + id);
    }
    apply_locked(id, obs, name);
    sweep_locked(now_());
    return entry_to_json(entries_[id], now_());
}

RpcDispatchOutcome DeviceConnectionService::check_device(const json& params) {
    const std::string id = param_string(params, 0);
    if (id.empty()) {
        return error(-32602, "Invalid params: need device id");
    }

    std::string name;
    std::string endpoint;
    RpcProbe probe;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        sync_devices_locked();
        const auto it = entries_.find(id);
        if (it == entries_.end()) {
            return error(-32000, "Unknown device: " + id);
        }
        name = it->second.name;
        endpoint = it->second.endpoint;
        probe = rpc_probe_;
    }

    // 网络 I/O 在锁外（probe_device 同纪律）。台账无 endpoint：直接落
    // 一条 offline 观察（detail 记原因），UI 置灰文案的数据源
    ChannelObservation obs;
    obs.at = now_();
    if (endpoint.empty()) {
        obs.detail = "no endpoint known; re-pair with endpoint";
    } else {
        if (!probe) {
            return error(-32000, "Rpc probe not configured");
        }
        const bool ok = probe(endpoint);
        obs.reachable = ok;
        obs.direct_up = ok;  // RPC 直连可达（无中继参与）；测量方式记 detail
        obs.detail = ok ? "rpc probe ok" : "rpc probe failed";
    }

    std::lock_guard<std::mutex> lock(mutex_);
    sync_devices_locked();
    const auto it = entries_.find(id);
    if (it == entries_.end()) {
        // 探活期间台账移除了该设备：观察无处安放，如实回未知
        return error(-32000, "Unknown device: " + id);
    }
    apply_locked(id, obs, name);
    sweep_locked(now_());
    return entry_to_json(entries_[id], now_());
}

} // namespace falcon::daemon::rpc
