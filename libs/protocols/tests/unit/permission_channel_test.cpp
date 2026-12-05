//! 按设备授权同步跑上真加密信道（DDC-010 传输面条款）：
//! PermissionChangeBroadcaster/Applier 的三条传输缝经 SyncChannelMux
//! 的授权帧型（GRP1 0x04..0x06）走 DTLS 数据通道——授予/撤销收敛、
//! 缺口经补档请求整表反查、与组同步帧同通道分流互不串扰。

#include "device_channel_test_helpers.hpp"

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/device_group.hpp>
#include <falcon/protocols/net/device_permission.hpp>
#include <falcon/protocols/net/group_channel.hpp>
#include <falcon/protocols/net/group_sync.hpp>
#include <falcon/protocols/net/permission_sync.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace {

using falcon::net::DeviceCapability;
using falcon::net::DeviceChannelConfig;
using falcon::net::DeviceChannelSession;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::DevicePermissionStore;
using falcon::net::GroupChange;
using falcon::net::GroupChangeApplier;
using falcon::net::GroupChangeBroadcaster;
using falcon::net::GroupMember;
using falcon::net::PermissionChange;
using falcon::net::PermissionChangeApplier;
using falcon::net::PermissionChangeBroadcaster;
using falcon::net::SyncChannelMux;

/// 确定性假设备 id（同 group_channel_test 姿态，程序生成不手抄）
std::string fake_device_id(char seed)
{
    std::string id;
    id.reserve(64);
    for (int i = 0; i < 32; ++i) {
        const char hi = static_cast<char>('a' + (seed + i) % 6);
        const char lo = static_cast<char>('0' + (seed * 3 + i) % 10);
        id.push_back(hi);
        id.push_back(lo);
    }
    return id;
}

/// 双端开通道（打洞先行 + 交汇点信令），成功返回 true
bool open_channel_pair(DeviceChannelSession& alice, DeviceChannelSession& bob)
{
    if (!dc_test::punch_loopback_first("perm-chan")) {
        return false;
    }
    dc_test::Rendezvous rz;
    dc_test::LinkedSignaling sig_a(&rz, 0);
    dc_test::LinkedSignaling sig_b(&rz, 1);
    bool opened_a = false;
    std::thread thread_a([&] { opened_a = alice.open(sig_a); });
    const bool opened_b = bob.open(sig_b);
    thread_a.join();
    return opened_a && opened_b;
}

/// 本端装配：授权表副本 + 发送/接收两侧 + mux（bind_permissions 注入）
struct PermNode {
    DevicePermissionStore perms;
    PermissionChangeBroadcaster broadcaster;
    PermissionChangeApplier applier;
    SyncChannelMux mux;

    PermNode()
        : perms([] { return std::int64_t{2000}; }),
          broadcaster(perms),
          applier(perms)
    {
        mux.bind_permissions(broadcaster, applier);
    }
};

/// 有界轮询直到条件成立（pump 异步）
template <typename Pred>
bool wait_until(Pred&& done, int rounds = 100)
{
    for (int i = 0; i < rounds && !done(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return done();
}

/// 授予 bob 传送（v1）→ 广播 → 撤销（v2）→ 广播：两副本 check 翻转，
/// 编解码往返等值 + 类型混淆/尾随垃圾拒收（纯函数面同文件钉死）
TEST(PermissionChannelTest, RevokeConvergesOverEncryptedChannel)
{
    const std::string alice_id = fake_device_id('a');
    const std::string bob_id = fake_device_id('b');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    PermNode alice;
    PermNode bob;
    alice.mux.attach(bob_id, channel_a);
    bob.mux.attach(alice_id, channel_b);

    alice.broadcaster.peer_online(bob_id);

    const PermissionChange grant =
        alice.perms.grant(bob_id, DeviceCapability::kFileTransfer, alice_id);
    ASSERT_EQ(1, grant.version);
    EXPECT_TRUE(alice.broadcaster.broadcast(grant));
    EXPECT_TRUE(wait_until([&] {
        return bob.perms.snapshot().version == 1;
    }));

    // 副本语义：bob 持有的 alice 表副本——传送放行、同步仍 default-deny
    EXPECT_TRUE(bob.perms.check(bob_id, DeviceCapability::kFileTransfer));
    EXPECT_FALSE(bob.perms.check(bob_id, DeviceCapability::kSync));

    // 变更帧往返等值（编解码闭环；含信封与 kind）
    const std::string frame = falcon::net::encode_permission_change(grant);
    EXPECT_EQ(falcon::net::GroupFrameKind::kPermChange,
              falcon::net::group_frame_kind(frame));
    PermissionChange decoded;
    ASSERT_TRUE(falcon::net::decode_permission_change(frame, decoded));
    EXPECT_EQ(grant.peer_id, decoded.peer_id);
    EXPECT_EQ(grant.capability, decoded.capability);
    EXPECT_EQ(grant.version, decoded.version);
    EXPECT_EQ(grant.actor_id, decoded.actor_id);
    EXPECT_EQ(grant.at, decoded.at);
    EXPECT_EQ(PermissionChange::Op::kGrant, decoded.op);
    // 信封错位 / 尾随垃圾 / 类型混淆一律拒收
    EXPECT_FALSE(falcon::net::decode_permission_change(frame + "x", decoded));
    GroupChange group_decoded;
    EXPECT_FALSE(falcon::net::decode_group_change(frame, group_decoded));
    DevicePermissionStore::Snapshot snap_decoded;
    EXPECT_FALSE(falcon::net::decode_permission_snapshot(frame, snap_decoded));

    // 撤销（v2）→ 广播 → 副本 check() 即刻翻 false（DDC-010 验收主句）
    const PermissionChange revoke =
        alice.perms.revoke(bob_id, DeviceCapability::kFileTransfer, alice_id);
    ASSERT_EQ(2, revoke.version);
    EXPECT_TRUE(alice.broadcaster.broadcast(revoke));
    EXPECT_TRUE(wait_until([&] {
        return bob.perms.snapshot().version == 2;
    }));
    EXPECT_FALSE(bob.perms.check(bob_id, DeviceCapability::kFileTransfer));
    EXPECT_EQ(alice.perms.snapshot().version, bob.perms.snapshot().version);
    ASSERT_EQ(alice.perms.snapshot().grants.size(),
              bob.perms.snapshot().grants.size());
}

/// bob 缺 v1（帧在通道排队期间被取走=应用层未达）→ v2 到达即 kGap →
/// 补档请求经真信道反查 → alice 快照整发 → 整表种子后 check 与版本齐平
TEST(PermissionChannelTest, GapFillsViaSnapshotRequestOverChannel)
{
    const std::string alice_id = fake_device_id('c');
    const std::string bob_id = fake_device_id('d');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    PermNode alice;
    PermNode bob;
    alice.mux.attach(bob_id, channel_a);
    // bob 侧 pump 未挂：v1 帧抵达 bob 通道队列但无人消费

    alice.broadcaster.peer_online(bob_id);
    const PermissionChange v1 =
        alice.perms.grant(bob_id, DeviceCapability::kFileTransfer, alice_id);
    ASSERT_EQ(1, v1.version);
    EXPECT_TRUE(alice.broadcaster.broadcast(v1));
    // 从 bob 通道队列取走 v1（模拟传输丢失/陈旧包未达应用层）
    std::string lost;
    ASSERT_TRUE(channel_b.wait_message(lost));
    EXPECT_EQ(falcon::net::GroupFrameKind::kPermChange,
              falcon::net::group_frame_kind(lost));

    // bob 上线挂泵：v2 撤销到达时本地版本 0 → kGap → 补档请求 → 快照整发
    bob.mux.attach(alice_id, channel_b);
    const PermissionChange v2 =
        alice.perms.revoke(bob_id, DeviceCapability::kFileTransfer, alice_id);
    ASSERT_EQ(2, v2.version);
    EXPECT_TRUE(alice.broadcaster.broadcast(v2));

    EXPECT_TRUE(wait_until([&] {
        return bob.perms.snapshot().version == 2;
    })) << "gap fill did not converge";
    EXPECT_FALSE(bob.perms.check(bob_id, DeviceCapability::kFileTransfer));
    // 补档后同 v2 重投即去重：版本不再推进
    EXPECT_EQ(falcon::net::ApplyPermissionStatus::kDuplicate,
              bob.applier.receive(v2, alice_id));
    EXPECT_EQ(2, bob.perms.snapshot().version);
}

/// 组与授权两族帧共用一条通道一枚 mux（一泵按 kind 分流）：组版本门与
/// 授权版本门各自收敛，互不串扰互不抢帧
TEST(PermissionChannelTest, GroupAndPermissionFramesShareOneChannel)
{
    const std::string alice_id = fake_device_id('e');
    const std::string bob_id = fake_device_id('f');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    // 组族装配（同 group_channel_test 姿态）
    DeviceGroupStore group_a([] { return std::int64_t{1000}; });
    DeviceGroupStore group_b([] { return std::int64_t{1000}; });
    GroupChangeBroadcaster group_bc_a(group_a);
    GroupChangeApplier group_ap_a(group_a);
    GroupChangeBroadcaster group_bc_b(group_b);
    GroupChangeApplier group_ap_b(group_b);

    PermNode alice;
    PermNode bob;
    alice.mux.bind_group(group_bc_a, group_ap_a);
    bob.mux.bind_group(group_bc_b, group_ap_b);
    alice.mux.attach(bob_id, channel_a);
    bob.mux.attach(alice_id, channel_b);

    alice.broadcaster.peer_online(bob_id);
    group_bc_a.peer_online(bob_id);

    // 授权变更与组变更先后广播：两族版本门独立收敛
    const PermissionChange grant =
        alice.perms.grant(bob_id, DeviceCapability::kStorageBrowse, alice_id);
    EXPECT_TRUE(alice.broadcaster.broadcast(grant));
    const DeviceGroupState created =
        group_a.create_group("shared-chan", alice_id, "alice");
    const GroupChange change = group_a.add_member(
        created.group_id, GroupMember{bob_id, "bob", 0, alice_id}, alice_id);
    EXPECT_TRUE(group_bc_a.broadcast(change));

    EXPECT_TRUE(wait_until([&] {
        DeviceGroupState bob_state;
        return bob.perms.snapshot().version == 1
               && group_b.snapshot(created.group_id, bob_state)
               && bob_state.version == 2;
    }));
    EXPECT_TRUE(bob.perms.check(bob_id, DeviceCapability::kStorageBrowse));
    DeviceGroupState bob_state;
    ASSERT_TRUE(group_b.snapshot(created.group_id, bob_state));
    ASSERT_EQ(2u, bob_state.members.size());
}

/// 垃圾授权帧直投通道（绕开编码面）：解不开即丢弃，本地表不动；无载荷
/// 形制被破坏的补档请求（多一字节）同样拒收；随后真变更照常入账
TEST(PermissionChannelTest, MalformedPermissionFrameDroppedWithoutStateChange)
{
    const std::string alice_id = fake_device_id('0');
    const std::string bob_id = fake_device_id('9');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    PermNode alice;
    PermNode bob;
    bob.mux.attach(alice_id, channel_b);

    EXPECT_TRUE(channel_b.send("GRP1\n\x04garbage-not-codec"));
    EXPECT_TRUE(channel_b.send("GRP1\n\x05truncated"));
    EXPECT_TRUE(channel_b.send("GRP1\n\x06extra-byte"));  // 补档请求无载荷
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const DevicePermissionStore::Snapshot state = bob.perms.snapshot();
    EXPECT_EQ(0, state.version);  // 空表 default-deny，未被动过
    EXPECT_TRUE(state.grants.empty());
    // 帧级复核：无载荷形制与能力越界的拒收
    EXPECT_TRUE(falcon::net::decode_permission_snapshot_request(
        falcon::net::encode_permission_snapshot_request()));
    EXPECT_FALSE(falcon::net::decode_permission_snapshot_request(
        falcon::net::encode_permission_snapshot_request() + "x"));
    EXPECT_EQ(falcon::net::GroupFrameKind::kPermSnapshotRequest,
              falcon::net::group_frame_kind(
                  falcon::net::encode_permission_snapshot_request()));

    // 挂上 alice 通道再同步一条真变更：丢弃逻辑不伤正常入账
    alice.mux.attach(bob_id, channel_a);
    alice.broadcaster.peer_online(bob_id);
    const PermissionChange grant =
        alice.perms.grant(bob_id, DeviceCapability::kSync, alice_id);
    EXPECT_TRUE(alice.broadcaster.broadcast(grant));
    EXPECT_TRUE(wait_until([&] {
        return bob.perms.snapshot().version == 1;
    }));
    EXPECT_TRUE(bob.perms.check(bob_id, DeviceCapability::kSync));
}

} // namespace
