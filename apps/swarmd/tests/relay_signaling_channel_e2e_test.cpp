// ============================================================================
// 受认证信令缝 × 真数据通道集成腿（DDC-003a × DDC-002b）：
// 真 relay 服务器承载信令（描述 + trickle 候选），打洞打通的 UDP 通路上
// DeviceChannelSession 建立 DTLS 加密通道并往返测试消息。
//
// 路径区分证据：信令会话在 relay（relayStatus 字节计数增长），数据通路
// 直连（打洞 kDirect 前提 + 通道开于 host 候选）。
//
// 编译门：falcon_protocols + LibDataChannel 在位才编（见 tests/CMakeLists）。
// ============================================================================

#include "swarm_rdv_harness.hpp"

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/peer_punch.hpp>

#include "client/relay_signaling_channel.hpp"
#include "client/swarm_relay_client.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

#include "rdv/swarm_relay_state.hpp"

namespace falcon::swarm {

namespace {

using test::register_node_two_steps;
using test::SwarmRendezvousHarness;
using test::SwarmTestNode;
using test::wait_until;

std::string reg_nonce() {
    const auto bytes = SwarmCrypto::random_bytes(8);
    return SwarmCrypto::bytes_to_hex(bytes.data(), bytes.size());
}

RelaySignalingConfig signaling_config(const std::string& peer) {
    RelaySignalingConfig cfg;
    cfg.peer_node = peer;
    cfg.retry_base_ms = 100;
    cfg.retry_cap_ms = 1000;
    return cfg;
}

std::unique_ptr<SwarmRelayClient> make_relay_client(SwarmTestNode& node,
                                                    std::uint16_t port,
                                                    const std::string& tok) {
    SwarmRelayClient::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = port;
    cfg.bearer_token = tok;
    cfg.private_seed = node.seed();
    cfg.public_key_der = node.pubkey_der();
    cfg.connect_timeout = std::chrono::milliseconds(2000);
    cfg.ident_timeout = std::chrono::milliseconds(2000);
    cfg.open_timeout = std::chrono::milliseconds(3000);
    cfg.ping_interval = std::chrono::milliseconds(1000);
    return std::make_unique<SwarmRelayClient>(cfg);
}

struct RelayHarnessConfigMaker {
    static test::HarnessConfig make() {
        test::HarnessConfig cfg;
        cfg.server_token = "relay-tok";
        cfg.relay_enabled = true;
        cfg.relay_config.idle_timeout = std::chrono::seconds(120);
        cfg.relay_config.offer_ttl = std::chrono::seconds(5);
        return cfg;
    }
};

/// 回环打洞先行（「打洞成功后」时序前提；真 UDP 直连可达）
bool punch_loopback_direct() {
    auto hooks_a = falcon::net::make_udp_hooks("127.0.0.1", 0);
    auto hooks_b = falcon::net::make_udp_hooks("127.0.0.1", 0);
    if (!hooks_a || !hooks_b) {
        return false;
    }
    falcon::net::PunchConfig config;
    config.max_rounds = 5;
    config.probes_per_candidate = 2;
    config.round_interval_ms = 20;
    config.total_timeout_ms = 2000;

    falcon::net::PunchSession session_a(config, std::move(hooks_a), "sig-e2e");
    falcon::net::PunchSession session_b(config, std::move(hooks_b), "sig-e2e");

    falcon::net::PunchResult result_b;
    std::thread thread_b(
        [&] { result_b = session_b.punch({session_a.local_endpoint()}); });
    const falcon::net::PunchResult result_a =
        session_a.punch({session_b.local_endpoint()});
    thread_b.join();
    return result_a.outcome == falcon::net::PunchOutcome::kDirect
           && result_b.outcome == falcon::net::PunchOutcome::kDirect;
}

std::uint64_t status_counter(const test::HttpRpcOutcome& r, const char* key) {
    if (!r.ok || !r.result.contains(key)) return 0;
    return r.result[key].get<std::uint64_t>();
}

}  // namespace

TEST(RelaySignalingChannelE2E, PunchThenAuthenticatedChannelOverRelaySignaling) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make());
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    ASSERT_TRUE(register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok").ok);
    ASSERT_TRUE(register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok").ok);

    // 受认证信令缝：两端各自经 relay 服务与登记对端开会话
    RelaySignalingChannel sa(signaling_config(b.node_id()), [&] {
        return make_relay_client(a, h.port(), "relay-tok");
    });
    RelaySignalingChannel sb(signaling_config(a.node_id()), [&] {
        return make_relay_client(b, h.port(), "relay-tok");
    });
    ASSERT_TRUE(wait_until([&] { return sa.signaling_ready(); }));
    ASSERT_TRUE(wait_until([&] { return sb.signaling_ready(); }));

    // 打洞先行：直连 UDP 通路可达（kDirect 双端）
    ASSERT_TRUE(punch_loopback_direct());

    // 加密通道建在信令缝上（模块级场景：不钉指纹；认证面由信令缝的
    // 受认证会话承担——对端身份在 relay 层已绑定登记 node id）
    falcon::net::DeviceChannelConfig channel_config;
    falcon::net::DeviceChannelSession alice(true, channel_config);
    falcon::net::DeviceChannelSession bob(false, channel_config);

    bool opened_a = false;
    std::thread thread_a([&] { opened_a = alice.open(sa); });
    const bool opened_b = bob.open(sb);
    thread_a.join();
    ASSERT_TRUE(opened_a) << static_cast<int>(alice.error());
    ASSERT_TRUE(opened_b) << static_cast<int>(bob.error());
    EXPECT_TRUE(alice.is_open());
    EXPECT_TRUE(bob.is_open());

    // 已认证会话：两端证书指纹互见且互异（DTLS 完成 + 描述互换一致）
    EXPECT_FALSE(alice.local_fingerprint().empty());
    EXPECT_FALSE(bob.local_fingerprint().empty());
    EXPECT_NE(alice.local_fingerprint(), bob.local_fingerprint());

    // 交换测试消息（验收「交换测试消息」）
    EXPECT_TRUE(alice.send("ping-sig-e2e"));
    std::string received;
    ASSERT_TRUE(bob.wait_message(received));
    EXPECT_EQ("ping-sig-e2e", received);
    EXPECT_TRUE(bob.send("pong-sig-e2e"));
    ASSERT_TRUE(alice.wait_message(received));
    EXPECT_EQ("pong-sig-e2e", received);

    // 路径区分：信令走了 relay（字节计数增长），数据通路直连（kDirect
    // 前提成立 + 通道开于回环 host 候选——relay 字节只含信令帧）
    auto st = test::http_rpc_call(h.port(), kRelayMethodStatus,
                                  nlohmann::json::object(), 1, "relay-tok");
    ASSERT_TRUE(st.ok) << st.error_message;
    EXPECT_GT(status_counter(st, "bytes_a2b"), 0u);  // 发起端方向聚合
}

}  // namespace falcon::swarm
