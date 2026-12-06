// ============================================================================
// falcon-channel-driver：DDC-006「跨 NAT 真机」通道腿验收驱动（A 端）。
//
// 全生产路径：持久身份 → rdv 注册/心跳 → relay 受认证信令互换打洞候选 →
// PunchSession 真 UDP 打洞 → 打洞结果注入 SwarmDeviceChannel（set_direct_peer
// 注入缝）→ 直连优先数据面。三幕剧本（编排方按 CH-PHASE 幕在 B 端宿主翻
// iptables 丢 UDP——网络级阻断，非进程内测试缝）：
//   PUNCH-RESULT outcome=...      打洞终态（同 falcon-punch-peer 形状）
//   CH-PHASE direct|blocked|back  幕开始（编排方在 B 端加/删 iptables 丢 UDP）
//   CH-MARKER <phase> ok using_relay=<b> direct_up=<b> marker=<hex>
// B 端：falcon-swarm-relay-peer（被动回显 "echo:<明文>"）+ falcon-punch-peer
//（receiver，打洞对端）；--channel-port 指向 B 端通道 socket（与打洞 socket
// 分离——打洞证路，通道走 B 端真 socket）。
//
// 用法：
//   falcon-channel-driver --show-id --key <pem>
//   falcon-channel-driver --relay-host H --relay-port P [--token TOK]
//                         --key <pem> --peer <HEX32>
//                         --advertise <ip> [--bind-port N]
//                         [--channel-port N]     # B 端通道 UDP 端口
//                         [--timeout-ms N] [--hold-ms N]
// 退出码：0 = 三幕回声齐；3 = 注册/信令失败；4 = 有幕未达；2 = 用法错误。
// ============================================================================

#include "client/relay_signaling_channel.hpp"
#include "client/swarm_client.hpp"
#include "client/swarm_device_channel.hpp"
#include "client/swarm_key_store.hpp"
#include "client/swarm_relay_client.hpp"

#include <falcon/protocols/net/peer_punch.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#error "channel driver acceptance tool is POSIX-first (linux acceptance window)"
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

/// 随机标记（进程内生成，逐幕独立）
std::string make_marker(const char* phase) {
    static std::atomic<unsigned> seq{0};
    std::ostringstream out;
    out << "FALCON-DDC006-" << phase << "-"
        << static_cast<unsigned>(::getpid()) << "-" << seq.fetch_add(1);
    return out.str();
}

/// 发送并等回声：直连/relay 形态切换窗口内 send 可能暂走不可达路径，
/// 重试到回声到达或超顶（回声按标记匹配，重复发送不误配）
bool send_and_wait_echo(SwarmDeviceChannel& channel,
                        std::mutex& rx_m,
                        std::condition_variable& rx_cv,
                        std::vector<std::string>& rx,
                        const std::string& marker,
                        int timeout_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    const std::string expect = "echo:" + marker;
    auto have_echo = [&] {
        std::lock_guard<std::mutex> lock(rx_m);
        return std::find(rx.begin(), rx.end(), expect) != rx.end();
    };
    while (!g_stop.load()) {
        if (have_echo()) return true;
        (void)channel.send(marker);
        std::unique_lock<std::mutex> lock(rx_m);
        rx_cv.wait_for(lock, std::chrono::milliseconds(300));
        if (std::chrono::steady_clock::now() >= deadline) break;
    }
    return have_echo();
}

void hold_window(int hold_ms) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(hold_ms);
    while (!g_stop.load()) {
        if (std::chrono::steady_clock::now() >= deadline) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}

}  // namespace

int main(int argc, char** argv) {
    ::signal(SIGTERM, on_signal);
    ::signal(SIGINT, on_signal);

    const std::string key_path =
        arg_value(argc, argv, "--key", "channel-driver-key.pem");
    const std::string relay_host =
        arg_value(argc, argv, "--relay-host", "127.0.0.1");
    const int relay_port = to_int(arg_value(argc, argv, "--relay-port", "7800"), 7800);
    const std::string token = arg_value(argc, argv, "--token", "");
    const std::string peer = arg_value(argc, argv, "--peer", "");
    // 通道对端身份（falcon-swarm-relay-peer）；缺省回落 --peer（同一身份
    // 跑打洞+回显会自撞 relay 节点绑定——两进程一节点互踢）
    const std::string channel_peer = arg_value(argc, argv, "--channel-peer", peer);
    const std::string advertise = arg_value(argc, argv, "--advertise", "");
    const int bind_port = to_int(arg_value(argc, argv, "--bind-port", "0"), 0);
    const int channel_port = to_int(arg_value(argc, argv, "--channel-port", "0"), 0);
    const int timeout_ms = to_int(arg_value(argc, argv, "--timeout-ms", "8000"), 8000);
    const int hold_ms = to_int(arg_value(argc, argv, "--hold-ms", "12000"), 12000);

    std::string key_error;
    SwarmKeyMaterial key = load_or_create_swarm_key(key_path, &key_error);
    if (!key.valid()) {
        std::cerr << "channel-driver: key load failed: " << key_error << "\n";
        return 3;
    }
    std::cout << "NODE " << key.node_id << std::endl;
    if (has_flag(argc, argv, "--show-id")) return 0;

    if (peer.empty()) {
        std::cerr << "channel-driver: --peer <node_id> required\n";
        return 2;
    }
    if (advertise.empty()) {
        std::cerr << "channel-driver: --advertise <ip> required\n";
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
        std::cerr << "channel-driver: rdv register failed: " << rdv_error << "\n";
        return 3;
    }

    // 随机初始相位（同 falcon-punch-peer：破信令重连反相锁死）
    {
        const unsigned seed = static_cast<unsigned>(::getpid()) ^
                              static_cast<unsigned>(time(nullptr));
        srand(seed);
        std::this_thread::sleep_for(
            std::chrono::milliseconds(static_cast<long>(rand() % 900)));
    }

    // 打洞腿（信令缝 + PunchSession）在独立作用域：relay 节点绑定一节点
    // 一连接——通道腿的 relay 客户端 IDENT 前必须先释放信令缝的绑定
    PunchResult punch;
    punch.outcome = PunchOutcome::kFailed;
    punch.error = "no peer candidate";
    {
        // 受认证信令缝（打洞候选互换；重连退避同 punch-peer 收紧值）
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
            std::cerr << "channel-driver: signaling not ready in 30s\n";
            return 3;
        }
        std::cout << "READY" << std::endl;

        // 本端候选发布 + 对端候选收取（15s 有界）
        auto hooks = make_udp_hooks("0.0.0.0", static_cast<std::uint16_t>(bind_port));
        if (!hooks) {
            std::cerr << "channel-driver: udp socket init failed\n";
            return 3;
        }
        const PunchEndpoint bound = hooks->local_endpoint();
        const PunchEndpoint mine{advertise, bound.port};
        std::ostringstream cand;
        cand << "FPN1C " << mine.ip << " " << mine.port;
        channel.post_candidate(cand.str());
        std::cout << "CAND-SENT " << mine.ip << " " << mine.port << std::endl;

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

        // 真 UDP 打洞（对端缺席/超时即 kFailed——通道降级纯 relay，如实记录）
        if (!peer_cands.empty()) {
            PunchConfig punch_cfg;
            punch_cfg.total_timeout_ms = timeout_ms;
            PunchSession session(punch_cfg, std::move(hooks), "fpn1-acc");
            const auto t0 = std::chrono::steady_clock::now();
            punch = session.punch(peer_cands);
            const auto elapsed =
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - t0)
                    .count();
            std::ostringstream out;
            out << "PUNCH-RESULT outcome="
                << (punch.outcome == PunchOutcome::kDirect ? "kDirect" : "kFailed")
                << " remote=" << punch.remote.ip << ":" << punch.remote.port
                << " reflected=" << punch.local_reflected.ip << ":"
                << punch.local_reflected.port << " rounds=" << punch.rounds
                << " probes=" << punch.probes_sent << " elapsed_ms=" << elapsed
                << " error=\"" << punch.error << "\"";
            std::cout << out.str() << std::endl;
        } else {
            std::cout << "PUNCH-RESULT outcome=kFailed remote=0.0.0.0:0"
                      << " error=\"no peer candidate\"" << std::endl;
        }
    }
    // 信令缝已析构（RAII）；留出服务端 unbound 收口窗再 IDENT 通道腿
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    // 通道腿：relay 客户端 + SwarmDeviceChannel（直连优先，relay 兜底）
    auto relay_client = make_relay_client(relay_host, relay_port, token, key);
    if (!relay_client->start()) {
        std::cerr << "channel-driver: relay client start failed\n";
        return 3;
    }
    SwarmDeviceChannel::Config ccfg;
    ccfg.peer_node_id = channel_peer;
    ccfg.initiate = true;
    ccfg.probe_interval = std::chrono::milliseconds(150);
    ccfg.probe_timeout = std::chrono::milliseconds(80);
    ccfg.fail_threshold = 2;
    SwarmDeviceChannel channel_dev(*relay_client, ccfg);

    std::mutex rx_m;
    std::condition_variable rx_cv;
    std::vector<std::string> rx;
    channel_dev.set_message_handler([&](const std::string& plaintext) {
        std::lock_guard<std::mutex> lock(rx_m);
        rx.push_back(plaintext);
        rx_cv.notify_all();
    });
    if (!channel_dev.start()) {
        std::cerr << "channel-driver: device channel start failed\n";
        return 3;
    }
    // 打洞结果注入（set_direct_peer 注入缝）：打洞证路直连面；kFailed 时
    // 不注入——通道自始纯 relay
    if (punch.outcome == PunchOutcome::kDirect && channel_port > 0) {
        channel_dev.set_direct_peer(punch.remote.ip,
                                    static_cast<std::uint16_t>(channel_port));
        std::cout << "DIRECT-PEER " << punch.remote.ip << " " << channel_port
                  << std::endl;
    }

    int missed = 0;
    auto phase = [&](const char* name, int echo_timeout_ms) {
        std::cout << "CH-PHASE " << name << std::endl;
        // 翻规则窗：编排方按 CH-PHASE 幕在网络侧加/删阻断（ssh+nft 秒级），
        // 幕内先停 3s 再动数据面——否则首发送抢在阻断落位前走直连
        hold_window(3000);
        const std::string marker = make_marker(name);
        const bool ok = send_and_wait_echo(channel_dev, rx_m, rx_cv, rx,
                                           marker, echo_timeout_ms);
        // 形态采样窗：等探活健康面收敛（fail_threshold×probe_interval 量级）
        // 再采样，避免把切换中的形态记成终态
        hold_window(2000);
        std::ostringstream out;
        out << "CH-MARKER " << name
            << (ok ? " ok" : " missing")
            << " using_relay=" << (channel_dev.using_relay() ? 1 : 0)
            << " direct_up=" << (channel_dev.direct_up() ? 1 : 0)
            << " marker=" << marker;
        std::cout << out.str() << std::endl;
        if (!ok) ++missed;
        return ok;
    };

    // 幕 1：直连（编排方尚未阻断）→ 幕 2：B 端 iptables 丢 UDP →
    // 幕 3：解除阻断（探活恢复 → 直连切回）
    phase("direct", 5000);
    hold_window(hold_ms);
    phase("blocked", 10000);
    hold_window(hold_ms);
    phase("back", 10000);
    // 形态采样窗：探活恢复需要 fail_threshold×probe_interval 量级，
    // 幕后延迟采样避免把切换中的形态记成终态
    hold_window(1500);
    std::cout << "CH-FINAL using_relay="
              << (channel_dev.using_relay() ? 1 : 0)
              << " direct_up=" << (channel_dev.direct_up() ? 1 : 0)
              << " echoes=" << rx.size() << std::endl;

    channel_dev.stop();
    relay_client->stop();
    rdv_client.stop();
    return missed == 0 ? 0 : 4;
}
