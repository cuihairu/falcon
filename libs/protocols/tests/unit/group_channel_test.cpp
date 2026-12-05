//! Group sync over the real encrypted channel (DDC-007c 真信道接线)：
//! GroupChangeBroadcaster/Applier 的三条传输缝跑在 DDC-002b 的 DTLS
//! datachannel 上——成员变更经真信道传播收敛、缺口经补档请求反查快照、
//! 解不开的帧不入账。

#include "device_channel_test_helpers.hpp"

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/device_group.hpp>
#include <falcon/protocols/net/group_channel.hpp>
#include <falcon/protocols/net/group_sync.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <string>
#include <thread>

namespace {

using falcon::net::DeviceChannelConfig;
using falcon::net::DeviceChannelSession;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::GroupChange;
using falcon::net::GroupChangeApplier;
using falcon::net::GroupChangeBroadcaster;
using falcon::net::GroupMember;
using falcon::net::SyncChannelMux;

/// 确定性假设备 id（64 小写 hex 形态，程序生成不手抄）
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
    if (!dc_test::punch_loopback_first("grp-chan")) {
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

/// 本端装配：store + 发送/接收两侧 + mux（binder 注入接缝）
struct Node {
    DeviceGroupStore store;
    GroupChangeBroadcaster broadcaster;
    GroupChangeApplier applier;
    SyncChannelMux mux;
    std::string id;

    explicit Node(const std::string& device_id)
        : store([&t = clock_tick] {
              return std::int64_t{1000} + t.fetch_add(1);
          }),
          broadcaster(store),
          applier(store),
          id(device_id)
    {
        mux.bind_group(broadcaster, applier);
    }

    DeviceGroupState state(const std::string& group_id)
    {
        DeviceGroupState out;
        EXPECT_TRUE(store.snapshot(group_id, out));
        return out;
    }

 private:
    static std::atomic<int> clock_tick;
};

std::atomic<int> Node::clock_tick{0};

TEST(GroupChannelTest, MemberChangeConvergesOverEncryptedChannel)
{
    const std::string alice_id = fake_device_id('a');
    const std::string bob_id = fake_device_id('b');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;  // pump 收帧硬顶短：停链秒级可观测
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    Node alice(alice_id);
    Node bob(bob_id);

    alice.mux.attach(bob_id, channel_a);
    bob.mux.attach(alice_id, channel_b);

    // alice 创建组（v1，自身首个成员），bob 上线
    const DeviceGroupState created =
        alice.store.create_group("falcon-team", alice_id, "alice");
    const std::string group_id = created.group_id;
    alice.broadcaster.peer_online(bob_id);

    // 本地变更广播 → 真信道 → bob 入账：版本收敛一致
    const GroupChange change = alice.store.add_member(
        group_id, GroupMember{bob_id, "bob", 0, alice_id}, alice_id);
    EXPECT_TRUE(alice.broadcaster.broadcast(change));

    // 轮询收敛（pump 异步，有界等）
    bool converged = false;
    for (int i = 0; i < 100 && !converged; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        DeviceGroupState bob_state;
        if (bob.store.snapshot(group_id, bob_state)
            && bob_state.version == 2) {
            converged = true;
        }
    }
    ASSERT_TRUE(converged);

    // 整表等值：成员表与版本双一致
    const DeviceGroupState a_state = alice.state(group_id);
    const DeviceGroupState b_state = bob.state(group_id);
    EXPECT_EQ(a_state.version, 2);
    ASSERT_EQ(a_state.members.size(), 2u);
    ASSERT_EQ(b_state.members.size(), a_state.members.size());
    for (std::size_t i = 0; i < a_state.members.size(); ++i) {
        EXPECT_EQ(a_state.members[i].device_id, b_state.members[i].device_id);
    }

    // 变更帧往返等值（编解码闭环；含信封与 kind）
    const std::string frame = falcon::net::encode_group_change(change);
    EXPECT_EQ(falcon::net::GroupFrameKind::kChange,
              falcon::net::group_frame_kind(frame));
    GroupChange decoded;
    ASSERT_TRUE(falcon::net::decode_group_change(frame, decoded));
    EXPECT_EQ(falcon::net::change_identity(change),
              falcon::net::change_identity(decoded));
    // 信封错位 / 尾随垃圾 / 类型混淆一律拒收
    EXPECT_FALSE(falcon::net::decode_group_change(frame + "x", decoded));
    DeviceGroupState state_decoded;
    EXPECT_FALSE(falcon::net::decode_group_snapshot(frame, state_decoded));
    std::string group_id_out;
    EXPECT_FALSE(falcon::net::decode_snapshot_request(frame, group_id_out));
}

TEST(GroupChannelTest, GapFillsViaSnapshotRequestOverChannel)
{
    const std::string alice_id = fake_device_id('c');
    const std::string bob_id = fake_device_id('d');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    Node alice(alice_id);
    Node bob(bob_id);
    alice.mux.attach(bob_id, channel_a);
    bob.mux.attach(alice_id, channel_b);

    const DeviceGroupState created =
        alice.store.create_group("gap-team", alice_id, "alice");
    const std::string group_id = created.group_id;

    // bob 未上线时的 v2 变更不达（broadcaster 只投在线名册）
    alice.broadcaster.peer_offline(bob_id);
    const GroupChange v2 = alice.store.add_member(
        group_id, GroupMember{fake_device_id('e'), "carol", 0, alice_id},
        alice_id);
    EXPECT_FALSE(alice.broadcaster.broadcast(v2));

    // bob 上线后的 v3 可达——但 bob 本地无组（连 v2 都没见过）：版本门
    // kUnknownGroup → 补档请求经真信道反查 → alice 快照整发 → 收敛
    alice.broadcaster.peer_online(bob_id);
    const GroupChange v3 = alice.store.add_member(
        group_id, GroupMember{bob_id, "bob", 0, alice_id}, alice_id);
    EXPECT_TRUE(alice.broadcaster.broadcast(v3));

    bool converged = false;
    for (int i = 0; i < 150 && !converged; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        DeviceGroupState bob_state;
        if (bob.store.snapshot(group_id, bob_state)
            && bob_state.version == 3) {
            converged = true;
        }
    }
    ASSERT_TRUE(converged) << "gap fill did not converge";
    const DeviceGroupState b_state = bob.state(group_id);
    ASSERT_EQ(3u, b_state.members.size());
    EXPECT_EQ(3, b_state.version);
}

TEST(GroupChannelTest, MalformedFrameDroppedWithoutStateChange)
{
    const std::string alice_id = fake_device_id('f');
    const std::string bob_id = fake_device_id('0');

    DeviceChannelConfig config;
    config.message_timeout_ms = 200;
    DeviceChannelSession channel_a(true, config);
    DeviceChannelSession channel_b(false, config);
    ASSERT_TRUE(open_channel_pair(channel_a, channel_b));

    Node alice(alice_id);
    Node bob(bob_id);
    bob.mux.attach(alice_id, channel_b);

    const DeviceGroupState created =
        bob.store.create_group("guard-team", bob_id, "bob");
    const std::string group_id = created.group_id;

    // 垃圾帧直投通道（绕开编码面）：pump 解不开即丢弃，本地态不动
    EXPECT_TRUE(channel_b.send("GRP1\n\x01garbage-not-codec"));
    EXPECT_TRUE(channel_b.send("totally-unrelated-frame"));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));

    const DeviceGroupState state = bob.state(group_id);
    EXPECT_EQ(1, state.version);
    ASSERT_EQ(1u, state.members.size());
    EXPECT_EQ(bob_id, state.members[0].device_id);

    // 挂上 alice 通道再同步一条真变更：丢弃逻辑不伤正常入账
    alice.mux.attach(bob_id, channel_a);
    bob.broadcaster.peer_online(alice_id);
    const GroupChange change = bob.store.add_member(
        group_id, GroupMember{alice_id, "alice", 0, bob_id}, bob_id);
    EXPECT_TRUE(bob.broadcaster.broadcast(change));
    bool converged = false;
    for (int i = 0; i < 100 && !converged; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        DeviceGroupState alice_state;
        if (alice.store.snapshot(group_id, alice_state)
            && alice_state.version == 2) {
            converged = true;
        }
    }
    ASSERT_TRUE(converged);
}

} // namespace
