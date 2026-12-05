// ============================================================================
// falcon-punch-peer：跨机打洞验收对端（DDC-002「两台设备」验收面）。
//
// 每台设备一个真实节点：持久 Ed25519 身份（load_or_create_swarm_key）→
// rdv 注册 + 心跳（SwarmClient）→ relay IDENT（SwarmRelayClient）→
// 受认证信令缝（RelaySignalingChannel）互换打洞候选（"FPN1C ip port"）
// → PunchSession 真 UDP 打洞（kDirect / 有界 kFailed）。
//
// 用法：
//   falcon-punch-peer --show-id --key <pem>
//   falcon-punch-peer --relay-host H --relay-port P [--token TOK]
//                     --key <pem> --peer <HEX32>
//                     --advertise <ip> [--bind-port N]
//                     [--role receiver|initiator|blackhole]
//                     [--timeout-ms N] [--hold-ms N]
//
// stdout 关键行（机器可 grep）：
//   NODE <node_id>            身份指纹（装配 --peer 用）
//   READY                     信令会话就绪
//   CAND-SENT <ip> <port>     本端候选已发布
//   CAND-PEER <ip> <port>     收到对端候选（每条一行）
//   PUNCH-RESULT outcome=...  打洞终态（kDirect 时含 remote/reflected）
//
// 退出码：0 = kDirect（或 blackhole 按窗收口）；3 = 信令/注册失败；
//         4 = 打洞未通（kFailed）；2 = 用法错误。
// ============================================================================

#include "client/relay_signaling_channel.hpp"
#include "client/swarm_client.hpp"
#include "client/swarm_key_store.hpp"
#include "client/swarm_relay_client.hpp"

#include <falcon/protocols/net/peer_punch.hpp>

#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#error "punch peer acceptance tool is POSIX-first (linux acceptance window)"
#else
#include <unistd.h>
#endif

using namespace falcon::swarm;
using falcon::net::PunchConfig;
using falcon::net::PunchEndpoint;
using falcon::net::PunchOutcome;
using falcon::net::PunchResult;
using falcon::net::PunchSession;
using falcon::net::make_udp_hooks;

namespace {

std::atomic<bool> g_stop{false};

void on_signal(int) { g_stop.store(true); }

std::string arg_value(int argc, char** argv, const std::string& name,
                      const std::string& fallback = {}) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (name == argv[i]) return argv[i + 1];
    }
    return fallback;
}

bool has_flag(int argc, char** argv, const std::string& name) {
    for (int i = 1; i < argc; ++i) {
        if (name == argv[i]) return true;
    }
    return false;
}

int to_int(const std::string& s, int fallback) {
    try {
        return std::stoi(s);
    } catch (...) {
        return fallback;
    }
}

/// "FPN1C <ip> <port>" → PunchEndpoint；非法返回 port==0
PunchEndpoint parse_candidate(const std::string& line) {
    PunchEndpoint ep;
    std::istringstream in(line);
    std::string tag;
    in >> tag;
    if (tag != "FPN1C") return ep;
    std::string ip;
    int port = 0;
    if (in >> ip >> port && port > 0 && port < 65536) {
        ep.ip = ip;
        ep.port = static_cast<std::uint16_t>(port);
    }
    return ep;
}

std::unique_ptr<SwarmRelayClient> make_relay_client(const std::string& host,
                                                    int port,
                                                    const std::string& token,
                                                    const SwarmKeyMaterial& key) {
    SwarmRelayClient::Config cfg;
    cfg.host = host;
    cfg.port = static_cast<std::uint16_t>(port);
    cfg.bearer_token = token;
    cfg.private_seed = key.private_seed;
    cfg.public_key_der = key.public_key_der;
    cfg.connect_timeout = std::chrono::milliseconds(2000);
    cfg.ident_timeout = std::chrono::milliseconds(2000);
    cfg.open_timeout = std::chrono::milliseconds(3000);
    cfg.ping_interval = std::chrono::milliseconds(1000);
    return std::make_unique<SwarmRelayClient>(cfg);
}

bool wait_signaling_ready(RelaySignalingChannel& channel, int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (!g_stop.load()) {
        if (channel.signaling_ready()) return true;
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return false;
}

}  // namespace

int main(int argc, char** argv) {
    ::signal(SIGTERM, on_signal);
    ::signal(SIGINT, on_signal);

    const std::string key_path =
        arg_value(argc, argv, "--key", "punch-peer-key.pem");
    const std::string relay_host =
        arg_value(argc, argv, "--relay-host", "127.0.0.1");
    const int relay_port = to_int(arg_value(argc, argv, "--relay-port", "7800"), 7800);
    const std::string token = arg_value(argc, argv, "--token", "");
    const std::string peer = arg_value(argc, argv, "--peer", "");
    const std::string advertise = arg_value(argc, argv, "--advertise", "");
    const int bind_port = to_int(arg_value(argc, argv, "--bind-port", "0"), 0);
    std::string role = arg_value(argc, argv, "--role", "receiver");
    const int timeout_ms = to_int(arg_value(argc, argv, "--timeout-ms", "8000"), 8000);
    const int hold_ms = to_int(arg_value(argc, argv, "--hold-ms", "15000"), 15000);

    std::string key_error;
    SwarmKeyMaterial key = load_or_create_swarm_key(key_path, &key_error);
    if (!key.valid()) {
        std::cerr << "punch-peer: key load failed: " << key_error << "\n";
        return 3;
    }
    std::cout << "NODE " << key.node_id << std::endl;
    if (has_flag(argc, argv, "--show-id")) return 0;

    if (peer.empty()) {
        std::cerr << "punch-peer: --peer <node_id> required\n";
        return 2;
    }
    if (advertise.empty()) {
        std::cerr << "punch-peer: --advertise <ip> required\n";
        return 2;
    }
    if (role != "receiver" && role != "initiator" && role != "blackhole") {
        std::cerr << "punch-peer: unknown --role " << role << "\n";
        return 2;
    }

    // rdv 注册 + 心跳（relay 的 is_registered 门防匿名白嫖带宽）
    SwarmClientConfig client_cfg;
    client_cfg.host = relay_host;
    client_cfg.port = relay_port;
    client_cfg.server_token = token;
    client_cfg.key_file = key_path;
    SwarmClient rdv_client(client_cfg, key);
    std::string rdv_error;
    if (!rdv_client.start(&rdv_error)) {
        std::cerr << "punch-peer: rdv register failed: " << rdv_error << "\n";
        return 3;
    }

    // 随机初始相位：RelaySignalingChannel 的 open 被拒即整链重建（断开
    // 再 IDENT），两端重连轮周期相同 + 恒定 RTT 时会确定性反相锁死
    // （回环 100% 复现，跨机也可能长档）——进程级随机起始相位破锁
    {
        const unsigned seed = static_cast<unsigned>(::getpid()) ^
                              static_cast<unsigned>(time(nullptr));
        srand(seed);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(static_cast<long>(rand() % 900)));
    }

    // 受认证信令缝（对登记对端双向钉死）；重连退避收紧——双方建链轮
    // 相位错开时靠快速重试收敛（慢退避会两相持续错过：open 到达时对端
    // 恰在重建轮）
    RelaySignalingConfig sig_cfg;
    sig_cfg.peer_node = peer;
    sig_cfg.retry_base_ms = 100;
    sig_cfg.retry_cap_ms = 600;
    sig_cfg.connect_timeout = std::chrono::milliseconds(1000);
    sig_cfg.ident_timeout = std::chrono::milliseconds(1000);
    sig_cfg.open_timeout = std::chrono::milliseconds(1500);
    RelaySignalingChannel channel(
        sig_cfg, [&] {
            return make_relay_client(relay_host, relay_port, token, key);
        });
    if (!wait_signaling_ready(channel, 30000)) {
        std::cerr << "punch-peer: signaling not ready in 30s\n";
        return 3;
    }
    std::cout << "READY" << std::endl;

    // 本端候选：真 UDP socket 绑定（端口系统分配或 --bind-port）
    auto hooks = make_udp_hooks("0.0.0.0", static_cast<std::uint16_t>(bind_port));
    if (!hooks) {
        std::cerr << "punch-peer: udp socket init failed\n";
        return 3;
    }
    const PunchEndpoint bound = hooks->local_endpoint();
    const PunchEndpoint mine{advertise, bound.port};
    std::ostringstream cand;
    cand << "FPN1C " << mine.ip << " " << mine.port;
    channel.post_candidate(cand.str());
    std::cout << "CAND-SENT " << mine.ip << " " << mine.port << std::endl;

    // 收对端候选（信令缝静默按短片轮询；15s 有界）
    std::vector<PunchEndpoint> peer_cands;
    {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(15000);
        while (peer_cands.empty() && !g_stop.load()) {
            const falcon::net::SignalingMessage msg = channel.wait(500);
            if (!msg.candidate.empty()) {
                const PunchEndpoint ep = parse_candidate(msg.candidate);
                if (ep.port != 0) {
                    peer_cands.push_back(ep);
                    std::cout << "CAND-PEER " << ep.ip << " " << ep.port
                              << std::endl;
                }
            }
            if (std::chrono::steady_clock::now() >= deadline) break;
        }
    }
    if (peer_cands.empty()) {
        std::cerr << "punch-peer: no peer candidate in 15s\n";
        return 3;
    }

    // blackhole 角色：只绑端口收包不回（对端打洞必须有界失败=超时面）
    if (role == "blackhole") {
        std::cout << "HOLD" << std::endl;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(hold_ms);
        PunchEndpoint from;
        std::vector<std::uint8_t> dropped;
        while (!g_stop.load()) {
            while (hooks->try_recv(from, dropped)) {
            }  // 吸掉全部探测包，绝不回
            if (std::chrono::steady_clock::now() >= deadline) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
        std::cout << "BYE" << std::endl;
        return 0;
    }

    // 真打洞（阻塞，至多 timeout_ms；两端同窗即同时开）
    PunchConfig punch_cfg;
    punch_cfg.total_timeout_ms = timeout_ms;
    PunchSession session(punch_cfg, std::move(hooks), "fpn1-acc");
    const auto t0 = std::chrono::steady_clock::now();
    const PunchResult result = session.punch(peer_cands);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             std::chrono::steady_clock::now() - t0)
                             .count();

    std::ostringstream out;
    out << "PUNCH-RESULT outcome="
        << (result.outcome == PunchOutcome::kDirect ? "kDirect" : "kFailed")
        << " remote=" << result.remote.ip << ":" << result.remote.port
        << " reflected=" << result.local_reflected.ip << ":"
        << result.local_reflected.port << " rounds=" << result.rounds
        << " probes=" << result.probes_sent << " elapsed_ms=" << elapsed
        << " error=\"" << result.error << "\"";
    std::cout << out.str() << std::endl;

    rdv_client.stop();
    return result.outcome == PunchOutcome::kDirect ? 0 : 4;
}
