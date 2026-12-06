// ============================================================================
// swarm_relay_peer：relay e2e 的对端辅助进程（DDC-003 验收①③「两进程单机
// 测试」的 B 端）
//
// 一个真实节点：自带 Ed25519 身份 → 向 swarmd 注册 → relay IDENT 绑定 →
// SwarmDeviceChannel 被动端（initiate=false，探活回声 + 密文回显）。
//
// 用法：
//   swarm_relay_peer --host H --port P --token TOK
//                    --peer-node-id HEX32 --direct-port UDPPORT
// 就绪后 stdout 打印 "NODE <指纹>" 并 flush（父进程据此拿到 B 身份）。
// 运行至 SIGTERM / SIGINT，收口后 exit 0（gcda 铁律）。
// ============================================================================

#include "client/swarm_device_channel.hpp"
#include "client/swarm_relay_client.hpp"
#include "swarm_rdv_harness.hpp"

#include <atomic>
#include <csignal>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>

#ifdef _WIN32
#error "relay peer helper is POSIX-only (e2e companion)"
#else
#include <poll.h>
#include <unistd.h>
#endif

using namespace falcon::swarm;
using falcon::swarm::test::SwarmTestNode;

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

}  // namespace

int main(int argc, char** argv) {
    const std::string host = arg_value(argc, argv, "--host", "127.0.0.1");
    const std::uint16_t port = static_cast<std::uint16_t>(
        std::stoi(arg_value(argc, argv, "--port", "0")));
    const std::string token = arg_value(argc, argv, "--token", "");
    const std::string peer_id = arg_value(argc, argv, "--peer-node-id", "");
    const std::uint16_t direct_port = static_cast<std::uint16_t>(
        std::stoi(arg_value(argc, argv, "--direct-port", "0")));
    if (port == 0 || peer_id.empty()) {
        std::cerr << "relay peer: --port and --peer-node-id required\n";
        return 2;
    }

    ::signal(SIGTERM, on_signal);
    ::signal(SIGINT, on_signal);

    // 身份 + rdv 注册（注册 nonce 恒 16 lowercase hex——注册面形状门；
    // --host 即注册目标机——跨机验收时 relay 宿主的可达地址）
    SwarmTestNode node;
    const auto reg = test::register_node_two_steps(
        port, node, SwarmCrypto::bytes_to_hex(
                        SwarmCrypto::random_bytes(8).data(), 8),
        token, {}, nullptr, host);
    if (!reg.ok) {
        std::cerr << "relay peer: register failed: " << reg.error_message
                  << "\n";
        return 3;
    }

    SwarmRelayClient::Config rcfg;
    rcfg.host = host;
    rcfg.port = port;
    rcfg.bearer_token = token;
    rcfg.private_seed = node.seed();
    rcfg.public_key_der = node.pubkey_der();
    rcfg.connect_timeout = std::chrono::milliseconds(3000);
    rcfg.ident_timeout = std::chrono::milliseconds(3000);
    rcfg.open_timeout = std::chrono::milliseconds(3000);
    rcfg.ping_interval = std::chrono::milliseconds(1000);
    SwarmRelayClient relay(rcfg);
    if (!relay.start()) {
        std::cerr << "relay peer: relay start failed\n";
        return 4;
    }

    SwarmDeviceChannel::Config ccfg;
    ccfg.peer_node_id = peer_id;
    ccfg.initiate = false;  // 被动端：等父进程（A）发起会话
    ccfg.direct_listen_port = direct_port;
    ccfg.probe_interval = std::chrono::milliseconds(150);
    ccfg.probe_timeout = std::chrono::milliseconds(80);
    ccfg.fail_threshold = 2;
    SwarmDeviceChannel channel(relay, ccfg);
    channel.set_message_handler([&channel](const std::string& plaintext) {
        // 回显：直连/relay 双形态同一入口（通道自选路径）
        (void)channel.send("echo:" + plaintext);
    });
    if (!channel.start()) {
        std::cerr << "relay peer: channel start failed\n";
        return 5;
    }

    // 就绪通告（父进程锚定 B 身份；注册+IDENT 都已落地才到此）
    std::cout << "NODE " << node.node_id() << std::endl;

    // 只认 SIGTERM/SIGINT（g_stop）。不做 stdin EOF 收口：子进程常继承已
    // 关闭的 stdin（无终端环境），EOF 天然成立，会把刚就绪的节点立刻带崩
    while (!g_stop.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    channel.stop();
    relay.stop();
    return 0;
}
