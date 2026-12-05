//! 新设备凭邀请经真加密信道加入设备组（DDC-007b 传输面条款）：
//! 邀请送达与身份互换跑在 DTLS 数据通道上——加入设备出示签名邀请与
//! 证明文签名（私钥不出设备），主持成员 accept_remote_join 消费，
//! 入组变更经组同步帧链 + 补档缝使加入侧收敛；重放/伪证/冒名在线面
//! 上被拒且不烧码。

#include "device_channel_test_helpers.hpp"

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/device_group.hpp>
#include <falcon/protocols/net/device_id.hpp>
#include <falcon/protocols/net/group_channel.hpp>
#include <falcon/protocols/net/group_sync.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::net::DeviceChannelConfig;
using falcon::net::DeviceChannelSession;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::GroupChangeApplier;
using falcon::net::GroupChangeBroadcaster;
using falcon::net::GroupInviteLedger;
using falcon::net::InviteJoinAck;
using falcon::net::InviteJoinError;
using falcon::net::InviteJoinRequest;
using falcon::net::InviteJoinResult;
using falcon::net::SignedGroupInvite;
using falcon::net::SyncChannelMux;

/// 固定种子 → Ed25519 密钥对（同 device_group_test 姿态；确定性）
bool make_identity(unsigned char tag,
                   std::array<uint8_t, 32>& secret,
                   std::string& public_hex)
{
    secret.fill(tag);
    falcon::net::DeviceIdentity identity;
    if (!falcon::net::ed25519_keypair_from_seed(secret, identity)) {
        return false;
    }
    static const char* kDigits = "0123456789abcdef";
    for (uint8_t b : identity.public_key) {
        public_hex.push_back(kDigits[b >> 4]);
        public_hex.push_back(kDigits[b & 0x0f]);
    }
    return true;
}

/// 双端开通道（打洞先行 + 交汇点信令），成功返回 true
bool open_channel_pair(DeviceChannelSession& alice, DeviceChannelSession& peer)
{
    if (!dc_test::punch_loopback_first("inv-chan")) {
        return false;
    }
    dc_test::Rendezvous rz;
    dc_test::LinkedSignaling sig_a(&rz, 0);
    dc_test::LinkedSignaling sig_p(&rz, 1);
    bool opened_a = false;
    std::thread thread_a([&] { opened_a = alice.open(sig_a); });
    const bool opened_p = peer.open(sig_p);
    thread_a.join();
    return opened_a && opened_p;
}

/// 有界轮询直到条件成立（pump 异步）
template <typename Pred>
bool wait_until(Pred&& done, int rounds = 100)
{
    for (int i = 0; i < rounds && !done(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

/// 主持成员本端装配（组族 + 邀请台账 + mux 双绑）
struct HostNode {
    DeviceGroupStore groups;
    GroupInviteLedger ledger;
    GroupChangeBroadcaster broadcaster;
    GroupChangeApplier applier;
    SyncChannelMux mux;

    HostNode()
        : groups([] { return std::int64_t{5000}; }),
          ledger(groups),
          broadcaster(groups),
          applier(groups)
    {
        mux.bind_group(broadcaster, applier);
    }
};

/// 加入设备本端装配（空组副本 + mux；post-join 同步走既有补档缝）
struct JoinerNode {
    DeviceGroupStore groups;
    GroupChangeBroadcaster broadcaster;
    GroupChangeApplier applier;
    SyncChannelMux mux;

    JoinerNode()
        : groups([] { return std::int64_t{5000}; }),
          broadcaster(groups),
          applier(groups)
    {
        mux.bind_group(broadcaster, applier);
    }
};

/// 加入设备构造入组请求（邀请 + 证明文签名；私钥不出设备）
bool make_join_request(const SignedGroupInvite& invite,
                       const std::array<uint8_t, 32>& joiner_secret,
                       const std::string& joiner_id,
                       const std::string& joiner_name,
                       InviteJoinRequest& out)
{
    const std::string message = falcon::net::invite_join_proof_message(
        invite, joiner_id, joiner_name);
    const std::vector<uint8_t> bytes(message.begin(), message.end());
    if (!falcon::net::ed25519_sign(joiner_secret, bytes, out.proof)) {
        return false;
    }
    out.invite = invite;
    out.joining_device_id = joiner_id;
    out.joining_name = joiner_name;
    return true;
}

/// 主持成员侧的握手处理（策略形制：通道挂链已把对端钉到其设备 id，
/// 请求声称身份与通道身份不一致即拒；消费后变更走组广播链）
InviteJoinAck host_handle(HostNode& host,
                          const std::string& host_id,
                          const InviteJoinRequest& request,
                          const std::string& from_peer)
{
    InviteJoinAck ack;
    ack.group_id = request.invite.invite.group_id;
    if (from_peer != request.joining_device_id) {
        ack.error = InviteJoinError::kMalformed;
        return ack;
    }
    const InviteJoinResult result = falcon::net::accept_remote_join(
        host.ledger, host.groups, request.invite, host_id,
        request.joining_device_id, request.proof, request.joining_name);
    if (!result.ok()) {
        ack.error = result.error;
        return ack;
    }
    ack.version = result.change.version;
    host.broadcaster.broadcast(result.change);
    return ack;
}

/// 验收主链：签名邀请 + 证明文签名过真信道 → 消费入账 → 加入侧经
/// 组同步链收敛；只落 invite.group_id（别组不受影响）
TEST(InviteChannelTest, JoinerConvergesOverEncryptedChannel)
{
    std::array<uint8_t, 32> alice_secret{};
    std::array<uint8_t, 32> bob_secret{};
    std::string alice_id;
    std::string bob_id;
    ASSERT_TRUE(make_identity(0xA1, alice_secret, alice_id));
    ASSERT_TRUE(make_identity(0xB2, bob_secret, bob_id));

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    HostNode alice;
    JoinerNode bob;

    // alice 主持两组：目标组 + 别组（「只加入对应设备组」的对照面）
    const DeviceGroupState created =
        alice.groups.create_group("inv-team", alice_id, "alice");
    const std::string group_id = created.group_id;
    const DeviceGroupState other_created =
        alice.groups.create_group("other-team", alice_id, "alice");
    const std::string other_id = other_created.group_id;
    const SignedGroupInvite issued =
        alice.ledger.issue_invite(group_id, alice_id, alice_secret, 3600)
            .invite;

    // ack 面 + 入组请求面（ack 计数做到达锚：kNone 是合法缺省值，
    // 直接等 error 会形成空等）
    std::mutex ack_mutex;
    InviteJoinAck seen_ack;
    int ack_count = 0;
    bob.mux.bind_invite_acks([&](const InviteJoinAck& ack,
                                 const std::string&) {
        std::lock_guard<std::mutex> lock(ack_mutex);
        seen_ack = ack;
        ++ack_count;
    });
    alice.mux.bind_invites(
        [&](const InviteJoinRequest& request, const std::string& from) {
            return host_handle(alice, alice_id, request, from);
        });

    alice.mux.attach(bob_id, channel_a);
    bob.mux.attach(alice_id, channel_b);
    alice.broadcaster.peer_online(bob_id);

    InviteJoinRequest request;
    ASSERT_TRUE(
        make_join_request(issued, bob_secret, bob_id, "bob", request));
    EXPECT_TRUE(bob.mux.send_invite_join(alice_id, request));

    // ack：消费成功 + 版本 2
    EXPECT_TRUE(wait_until([&] {
        std::lock_guard<std::mutex> lock(ack_mutex);
        return ack_count >= 1;
    })) << "no ack arrived";
    {
        std::lock_guard<std::mutex> lock(ack_mutex);
        EXPECT_EQ(InviteJoinError::kNone, seen_ack.error);
        EXPECT_EQ(group_id, seen_ack.group_id);
        EXPECT_EQ(2, seen_ack.version);
    }
    {
        std::lock_guard<std::mutex> lock(ack_mutex);
        EXPECT_EQ(group_id, seen_ack.group_id);
        EXPECT_EQ(2, seen_ack.version);
    }

    // 加入侧收敛：经组同步链（v2 变更 → kUnknownGroup → 补档 → 快照）
    EXPECT_TRUE(wait_until([&] {
        DeviceGroupState state;
        return bob.groups.snapshot(group_id, state) && state.version == 2;
    })) << "joiner did not converge";
    DeviceGroupState bob_state;
    ASSERT_TRUE(bob.groups.snapshot(group_id, bob_state));
    ASSERT_EQ(2u, bob_state.members.size());
    EXPECT_EQ(bob_id, bob_state.members[1].device_id);
    EXPECT_EQ(alice_id, bob_state.members[1].added_by);

    // 只落 invite.group_id：别组对加入设备不可见
    DeviceGroupState other;
    EXPECT_FALSE(bob.groups.snapshot(other_id, other))
        << "joiner must not see other groups";
}

/// 线面拒绝语义：重放（重入）、烧码后他设备复用、伪证签名全拒收；
/// 伪证尝试不烧码（同邀请修正签名后可用）
TEST(InviteChannelTest, ReplaysAndForgeriesRejectedOverChannel)
{
    std::array<uint8_t, 32> alice_secret{};
    std::array<uint8_t, 32> bob_secret{};
    std::array<uint8_t, 32> carol_secret{};
    std::string alice_id;
    std::string bob_id;
    std::string carol_id;
    ASSERT_TRUE(make_identity(0xA1, alice_secret, alice_id));
    ASSERT_TRUE(make_identity(0xB2, bob_secret, bob_id));
    ASSERT_TRUE(make_identity(0xC3, carol_secret, carol_id));

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_ab_a(true, config);
    DeviceChannelSession channel_ab_b(false, config);
    DeviceChannelSession channel_ac_a(true, config);
    DeviceChannelSession channel_ac_c(false, config);
    ASSERT_TRUE(open_channel_pair(channel_ab_a, channel_ab_b));
    ASSERT_TRUE(open_channel_pair(channel_ac_a, channel_ac_c));

    HostNode alice;
    const DeviceGroupState created =
        alice.groups.create_group("replay-team", alice_id, "alice");
    const std::string group_id = created.group_id;

    std::mutex ack_mutex;
    InviteJoinAck last_ack;
    int ack_count = 0;
    auto record_ack = [&](const InviteJoinAck& ack, const std::string&) {
        std::lock_guard<std::mutex> lock(ack_mutex);
        last_ack = ack;
        ++ack_count;
    };
    auto wait_ack = [&](InviteJoinError error) {
        return wait_until([&] {
            std::lock_guard<std::mutex> lock(ack_mutex);
            return ack_count > 0 && last_ack.error == error;
        });
    };
    alice.mux.bind_invites(
        [&](const InviteJoinRequest& request, const std::string& from) {
            return host_handle(alice, alice_id, request, from);
        });

    alice.mux.attach(bob_id, channel_ab_a);
    alice.mux.attach(carol_id, channel_ac_a);
    alice.broadcaster.peer_online(bob_id);
    alice.broadcaster.peer_online(carol_id);

    // 第一段：bob 正常入组（v2）
    const SignedGroupInvite issued =
        alice.ledger.issue_invite(group_id, alice_id, alice_secret, 3600)
            .invite;
    JoinerNode bob;
    bob.mux.bind_invite_acks(record_ack);
    bob.mux.attach(alice_id, channel_ab_b);
    InviteJoinRequest request;
    ASSERT_TRUE(
        make_join_request(issued, bob_secret, bob_id, "bob", request));
    ASSERT_TRUE(bob.mux.send_invite_join(alice_id, request));
    EXPECT_TRUE(wait_ack(InviteJoinError::kNone));

    // 第二段：bob 原样重放 → 重入拒绝（kAlreadyMember），版本不动
    ASSERT_TRUE(bob.mux.send_invite_join(alice_id, request));
    EXPECT_TRUE(wait_ack(InviteJoinError::kAlreadyMember));
    {
        DeviceGroupState state;
        ASSERT_TRUE(alice.groups.snapshot(group_id, state));
        EXPECT_EQ(2, state.version);
    }

    // 第三段：carol 复用已烧码 → kUsed，carol 不在组
    JoinerNode carol;
    carol.mux.bind_invite_acks(record_ack);
    carol.mux.attach(alice_id, channel_ac_c);
    InviteJoinRequest carol_request;
    ASSERT_TRUE(make_join_request(issued, carol_secret, carol_id, "carol",
                                  carol_request));
    ASSERT_TRUE(carol.mux.send_invite_join(alice_id, carol_request));
    EXPECT_TRUE(wait_ack(InviteJoinError::kUsed));
    {
        DeviceGroupState state;
        ASSERT_TRUE(alice.groups.snapshot(group_id, state));
        for (const falcon::net::GroupMember& m : state.members) {
            EXPECT_NE(carol_id, m.device_id);
        }
    }

    // 第四段：伪证（签名位翻转）→ kBadKey 且不烧码——同邀请修正签名
    // 随后可用
    const SignedGroupInvite fresh =
        alice.ledger.issue_invite(group_id, alice_id, alice_secret, 3600)
            .invite;
    InviteJoinRequest forged;
    ASSERT_TRUE(make_join_request(fresh, carol_secret, carol_id, "carol",
                                  forged));
    forged.proof[0] ^= 0x01;
    ASSERT_TRUE(carol.mux.send_invite_join(alice_id, forged));
    EXPECT_TRUE(wait_ack(InviteJoinError::kBadKey));
    InviteJoinRequest honest;
    ASSERT_TRUE(
        make_join_request(fresh, carol_secret, carol_id, "carol", honest));
    ASSERT_TRUE(carol.mux.send_invite_join(alice_id, honest));
    EXPECT_TRUE(wait_ack(InviteJoinError::kNone));
    {
        DeviceGroupState state;
        ASSERT_TRUE(alice.groups.snapshot(group_id, state));
        EXPECT_EQ(3, state.version);
        EXPECT_EQ(3u, state.members.size());
    }
}

/// 垃圾握手帧直投通道（绕开编码面）：解不开即丢弃，处理面不被调用；
/// 形制破坏的 ack（错误码越界/尾随垃圾）同样拒收，真 ack 照常入面
TEST(InviteChannelTest, MalformedHandshakeFramesDropped)
{
    std::array<uint8_t, 32> alice_secret{};
    std::array<uint8_t, 32> bob_secret{};
    std::string alice_id;
    std::string bob_id;
    ASSERT_TRUE(make_identity(0xA1, alice_secret, alice_id));
    ASSERT_TRUE(make_identity(0xB2, bob_secret, bob_id));

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    HostNode alice;
    JoinerNode bob;

    std::atomic<int> requests{0};
    alice.mux.bind_invites(
        [&](const InviteJoinRequest&, const std::string&) {
            requests.fetch_add(1);
            InviteJoinAck ack;
            ack.error = InviteJoinError::kNone;
            return ack;
        });
    std::atomic<int> acks{0};
    bob.mux.bind_invite_acks(
        [&](const InviteJoinAck&, const std::string&) { acks.fetch_add(1); });

    alice.mux.attach(bob_id, channel_a);
    bob.mux.attach(alice_id, channel_b);

    // 垃圾请求/越界错误码 ack/尾随垃圾 ack：处理面零调用
    //（方向：channel_X.send 落在**对端**收件箱——给 alice 泵的帧经
    // channel_b 发，给 bob 泵的帧经 channel_a 发）
    EXPECT_TRUE(channel_b.send("GRP1\n\x07garbage-not-codec"));
    const std::string ack_frame = encode_invite_join_ack(
        InviteJoinAck{InviteJoinError::kUsed, "g", 1});
    EXPECT_TRUE(channel_a.send(encode_invite_join_ack(
        InviteJoinAck{static_cast<InviteJoinError>(11), "g", 1})));
    EXPECT_TRUE(channel_a.send(ack_frame + "x"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ(0, requests.load());
    EXPECT_EQ(0, acks.load());

    // 真 ack 照常入面（丢弃逻辑不伤正常消费）
    EXPECT_TRUE(channel_a.send(ack_frame));
    EXPECT_TRUE(wait_until([&] { return acks.load() == 1; }));
}

} // namespace
