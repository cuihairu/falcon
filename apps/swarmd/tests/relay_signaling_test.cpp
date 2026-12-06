// ============================================================================
// 受认证信令缝回环测试（DDC-003a）：真 SwarmRendezvousServer（/v1/relay 面）
// × 真 SwarmRelayClient × RelaySignalingChannel（被测）。
//
// 覆盖验收三腿：
//   ①受认证信令交换候选地址——两端经 relay 会话互换描述与候选行（内容
//     一致 + 到达序保持），会话只认登记对端（外来节点发起被拒）；
//   ②连接状态可区分——信令会话在 relay（signaling_ready + relayStatus
//     字节计数增长），数据通路属 DDC-002b 集成腿（e2e 文件单测）；
//   ③公网服务不可用按退避重试——死端点重试有界、次数单调增长，服务
//     复活后重连成功且信令恢复通行。
// ============================================================================

#include "swarm_rdv_harness.hpp"

#include "client/relay_signaling_channel.hpp"
#include "client/swarm_relay_client.hpp"

#include <gtest/gtest.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include "rdv/swarm_relay_state.hpp"

namespace falcon::swarm {

namespace {

using test::register_node_two_steps;
using test::SwarmRendezvousHarness;
using test::SwarmTestNode;
using test::wait_until;

// rdv 注册面 nonce 形状门：恒 16 lowercase hex
std::string reg_nonce() {
    const auto bytes = SwarmCrypto::random_bytes(8);
    return SwarmCrypto::bytes_to_hex(bytes.data(), bytes.size());
}

// 信令测试的短退避（用例秒级可观测；生产默认 200ms/4s）
RelaySignalingConfig signaling_config(const std::string& peer) {
    RelaySignalingConfig cfg;
    cfg.peer_node = peer;
    cfg.retry_base_ms = 80;
    cfg.retry_cap_ms = 200;
    cfg.connect_timeout = std::chrono::milliseconds(1000);
    cfg.ident_timeout = std::chrono::milliseconds(1000);
    cfg.open_timeout = std::chrono::milliseconds(1500);
    return cfg;
}

// client 装配：端点可变（atomic 端点 = 死/活切换缝），身份密钥固定
SwarmRelayClient::Config relay_client_config(SwarmTestNode& node,
                                             std::uint16_t port,
                                             const std::string& tok) {
    SwarmRelayClient::Config cfg;
    cfg.host = "127.0.0.1";
    cfg.port = port;
    cfg.bearer_token = tok;
    cfg.private_seed = node.seed();
    cfg.public_key_der = node.pubkey_der();
    cfg.connect_timeout = std::chrono::milliseconds(1000);
    cfg.ident_timeout = std::chrono::milliseconds(1000);
    cfg.open_timeout = std::chrono::milliseconds(1500);
    cfg.ping_interval = std::chrono::milliseconds(1000);
    return cfg;
}

std::unique_ptr<SwarmRelayClient> make_relay_client(SwarmTestNode& node,
                                                    std::uint16_t port,
                                                    const std::string& tok) {
    return std::make_unique<SwarmRelayClient>(
        relay_client_config(node, port, tok));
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

std::uint64_t status_counter(const test::HttpRpcOutcome& r, const char* key) {
    if (!r.ok || !r.result.contains(key)) return 0;
    return r.result[key].get<std::uint64_t>();
}

}  // namespace

// ①信令交换：两端经受认证 relay 会话互换描述与候选（内容一致 + 序保持）
TEST(RelaySignaling, ExchangeDescriptionAndCandidatesOverRelay) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make());
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    ASSERT_TRUE(register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok").ok);
    ASSERT_TRUE(register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok").ok);

    RelaySignalingChannel sa(signaling_config(b.node_id()), [&] {
        return make_relay_client(a, h.port(), "relay-tok");
    });
    RelaySignalingChannel sb(signaling_config(a.node_id()), [&] {
        return make_relay_client(b, h.port(), "relay-tok");
    });

    // 两端就绪：各自对 peer 的会话激活（对端的接受策略认登记对端）
    ASSERT_TRUE(wait_until([&] { return sa.signaling_ready(); }));
    ASSERT_TRUE(wait_until([&] { return sb.signaling_ready(); }));
    EXPECT_FALSE(sa.session_id().empty());
    EXPECT_FALSE(sb.session_id().empty());
    const int attempts_before = sa.connect_attempts();

    // 双向投递：描述 + 两条候选（先描述后候选的到达序是信令缝契约）
    const std::string sdp_a = "v=0\r\no=- 1 2 IN IP4 127.0.0.1\r\n"
                              "a=fingerprint:sha-256 AA:BB\r\n";
    sa.post_description(sdp_a);
    sa.post_candidate("candidate:1 1 UDP 2122252543 127.0.0.1 40001 typ host");
    sa.post_candidate("candidate:2 1 UDP 2122252543 127.0.0.1 40002 typ host");
    const std::string sdp_b = "v=0\r\no=- 9 9 IN IP4 127.0.0.1\r\n"
                              "a=fingerprint:sha-256 CC:DD\r\n";
    sb.post_description(sdp_b);
    sb.post_candidate("candidate:3 1 UDP 2122252543 127.0.0.1 50001 typ host");

    // b 端按序收齐 a 的三件
    const auto d_b = sb.wait(3000);
    ASSERT_FALSE(d_b.empty());
    EXPECT_EQ(sdp_a, d_b.sdp);
    EXPECT_TRUE(d_b.candidate.empty());
    const auto c1_b = sb.wait(3000);
    ASSERT_FALSE(c1_b.empty());
    EXPECT_EQ("candidate:1 1 UDP 2122252543 127.0.0.1 40001 typ host",
              c1_b.candidate);
    const auto c2_b = sb.wait(3000);
    ASSERT_FALSE(c2_b.empty());
    EXPECT_EQ("candidate:2 1 UDP 2122252543 127.0.0.1 40002 typ host",
              c2_b.candidate);

    // a 端按序收齐 b 的两件
    const auto d_a = sa.wait(3000);
    ASSERT_FALSE(d_a.empty());
    EXPECT_EQ(sdp_b, d_a.sdp);
    const auto c1_a = sa.wait(3000);
    ASSERT_FALSE(c1_a.empty());
    EXPECT_EQ("candidate:3 1 UDP 2122252543 127.0.0.1 50001 typ host",
              c1_a.candidate);

    // 无关帧不入信令队列（会话混用防御）：wait 静默回空
    EXPECT_TRUE(sa.wait(100).empty());

    // ②信令确实走了 relay（服务器字节计数随信令帧增长；双向两条会话
    // 都是「本端为发起端」形态，帧全落发起端方向计数——a2b 即
    // initiator→acceptor 聚合，非节点 a→b）
    auto st = test::http_rpc_call(h.port(), kRelayMethodStatus,
                                  nlohmann::json::object(), 1, "relay-tok");
    ASSERT_TRUE(st.ok);
    EXPECT_GT(status_counter(st, "bytes_a2b"), 0u);
    EXPECT_EQ(st.result["active"].get<int>(), 2);  // 双向两条信令会话
    EXPECT_EQ(attempts_before, 1);  // 服务在位：一轮建链成功无重试
}

// ①受认证面：登记对端之外的节点发起的会话被拒——信令缝不接外来者
TEST(RelaySignaling, UnattestedPeerOfferRefused) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make());
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b, outsider;
    ASSERT_TRUE(register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok").ok);
    ASSERT_TRUE(register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok").ok);
    ASSERT_TRUE(
        register_node_two_steps(h.port(), outsider, reg_nonce(), "relay-tok").ok);

    // 被叫端 a 上线在位（裸 client 绑定即可收 OFFER；接受策略只认 b）
    SwarmRelayClient ca(relay_client_config(a, h.port(), "relay-tok"));
    ca.set_accept_policy([&b](const SwarmRelayClient::OfferInfo& o) {
        return o.from == b.node_id();
    });
    ASSERT_TRUE(ca.start());

    // b 端信令缝只认 a
    RelaySignalingChannel sb(signaling_config(a.node_id()), [&] {
        return make_relay_client(b, h.port(), "relay-tok");
    });
    ASSERT_TRUE(wait_until([&] { return sb.signaling_ready(); }));

    // 局外人用自己的 client 直接对 b 开会话：b 的接受策略拒绝
    SwarmRelayClient co(
        relay_client_config(outsider, h.port(), "relay-tok"));
    ASSERT_TRUE(co.start());
    EXPECT_TRUE(co.open_session(b.node_id()).empty());

    // b 的信令缝不受波及：对 a 的会话仍就绪可用
    ASSERT_TRUE(sb.signaling_ready());
    sb.post_candidate("candidate:9 1 UDP 2122252543 127.0.0.1 60001 typ host");
    co.stop();
}

// ③公网服务不可用：死端点退避重试（次数单调增长、有界），服务复活后
// 重连成功且信令恢复通行
TEST(RelaySignaling, ServiceOutageRetriesWithBackoffUntilRecovery) {
    SwarmRendezvousHarness h(RelayHarnessConfigMaker::make());
    ASSERT_TRUE(h.ok());
    SwarmTestNode a, b;
    ASSERT_TRUE(register_node_two_steps(h.port(), a, reg_nonce(), "relay-tok").ok);
    ASSERT_TRUE(register_node_two_steps(h.port(), b, reg_nonce(), "relay-tok").ok);

    // 死端点：没人监听的回环口（connect 即拒）
    std::atomic<std::uint16_t> endpoint{0};
    {
        // 占一个端口再释放：拿「确定无监听」的端口号
        struct sockaddr_in addr {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        int fd = ::socket(AF_INET, SOCK_STREAM, 0);
        ASSERT_GE(fd, 0);
        ASSERT_EQ(::bind(fd, reinterpret_cast<struct sockaddr*>(&addr),
                         sizeof(addr)), 0);
        socklen_t len = sizeof(addr);
        ASSERT_EQ(::getsockname(fd, reinterpret_cast<struct sockaddr*>(&addr),
                                &len), 0);
        endpoint = ntohs(addr.sin_port);
        ::close(fd);
    }

    RelaySignalingChannel sa(signaling_config(b.node_id()), [&] {
        return make_relay_client(a, endpoint.load(), "relay-tok");
    });
    RelaySignalingChannel sb(signaling_config(a.node_id()), [&] {
        return make_relay_client(b, endpoint.load(), "relay-tok");
    });

    // 阶段一：服务不在——退避重试，尝试次数单调增长，wait 有界静默
    ASSERT_TRUE(wait_until([&] {
        return sa.connect_attempts() >= 3 && sb.connect_attempts() >= 3;
    }, 3000));
    const int attempts_a = sa.connect_attempts();
    const int attempts_b = sb.connect_attempts();
    EXPECT_FALSE(sa.signaling_ready());
    EXPECT_TRUE(sa.wait(100).empty());
    ASSERT_TRUE(wait_until([&] {
        return sa.connect_attempts() > attempts_a && sb.connect_attempts() > attempts_b;
    }, 3000));

    // 阶段二：服务复活（工厂端点切到活服务）——退避重连成功，信令通行
    endpoint = h.port();
    ASSERT_TRUE(wait_until([&] { return sa.signaling_ready(); }, 5000));
    ASSERT_TRUE(wait_until([&] { return sb.signaling_ready(); }, 5000));
    sa.post_description("v=0\r\no=- after-recovery\r\n");
    const auto msg = sb.wait(3000);
    ASSERT_FALSE(msg.empty());
    EXPECT_EQ("v=0\r\no=- after-recovery\r\n", msg.sdp);
}

}  // namespace falcon::swarm
