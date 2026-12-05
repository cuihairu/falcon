/**
 * @file group_sync_test.cpp
 * @brief 成员变更同步（DDC-007c）：广播/去重/缺口快照补档用例
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include <falcon/protocols/net/group_sync.hpp>

#include <gtest/gtest.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace falcon::net {
namespace {

std::string device_hex(unsigned char tag)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (int i = 0; i < 32; ++i) {
        out.push_back(kDigits[(tag >> 4) & 0x0f]);
        out.push_back(kDigits[tag & 0x0f]);
    }
    return out;
}

/// 全互联回环布：sink/requester 按目标 id 路由（真传输面随 002b 批替换）
struct Mesh {
    struct Node {
        std::string id;
        DeviceGroupStore store;
        GroupChangeBroadcaster broadcaster{store};
        GroupChangeApplier applier{store};

        explicit Node(const std::string& node_id)
            : id(node_id), store([] { return 1000; })
        {
        }
    };

    std::vector<std::unique_ptr<Node>> nodes;
    std::map<std::string, Node*> by_id;

    Node& add(const std::string& id)
    {
        nodes.push_back(std::make_unique<Node>(id));
        by_id[id] = nodes.back().get();
        return *nodes.back();
    }

    /// 全互联：变更按目标投递（带来源），快照请求向来源拉、快照回投
    void wire_all()
    {
        for (const auto& node : nodes) {
            const std::string from = node->id;
            node->broadcaster.set_change_sink(
                [this, from](const std::string& peer, const GroupChange& change) {
                    by_id.at(peer)->applier.receive(change, from);
                });
            node->broadcaster.set_snapshot_sink(
                [this](const std::string& peer, const DeviceGroupState& snap) {
                    by_id.at(peer)->applier.receive_snapshot(snap);
                });
            node->applier.set_snapshot_requester(
                [this, from](const std::string& source, const std::string& group) {
                    by_id.at(source)->broadcaster.send_snapshot(from, group);
                });
        }
    }
};

class GroupSyncTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        alice_ = device_hex(0xA1);
        bob_ = device_hex(0xB2);
        carol_ = device_hex(0xC3);
    }

    std::string alice_, bob_, carol_;
};

/* ------------------------------------------------------------------ */
/* 广播：在线成员收到带版本的变更，离线跳过、origin 不回声               */
/* ------------------------------------------------------------------ */

TEST_F(GroupSyncTest, BroadcastReachesOnlinePeersOnly)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& bob = mesh.add(bob_);
    Mesh::Node& carol = mesh.add(carol_);
    mesh.wire_all();

    const auto home = alice.store.create_group("home", alice_, "Alice");
    alice.broadcaster.peer_online(alice_);  // origin 在名册里也不回声
    alice.broadcaster.peer_online(bob_);
    alice.broadcaster.peer_online(carol_);

    falcon::net::GroupMember member;
    member.device_id = bob_;
    member.name = "Bob";
    const GroupChange change = alice.store.add_member(home.group_id, member, alice_);

    // 投递目标在发送侧 sink 记录（真投递面 = sender 的 sink，逐目标调用）
    std::vector<std::string> delivered;
    alice.broadcaster.set_change_sink(
        [&](const std::string& peer, const GroupChange&) { delivered.push_back(peer); });

    EXPECT_TRUE(alice.broadcaster.broadcast(change));
    // 集合断言（名册为 set，遍历有序但不依赖顺序）：恰为 bob + carol，
    // origin 不回声
    ASSERT_EQ(2u, delivered.size());
    EXPECT_EQ(bob_, delivered[0]);
    EXPECT_EQ(carol_, delivered[1]);

    // 零在线成员：false；离线成员不再收到
    alice.broadcaster.peer_offline(bob_);
    alice.broadcaster.peer_offline(carol_);
    EXPECT_FALSE(alice.broadcaster.broadcast(change));
    EXPECT_EQ(2u, delivered.size());
}

TEST_F(GroupSyncTest, BroadcastWithoutSinkReturnsFalse)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    const auto home = alice.store.create_group("home", alice_, "Alice");
    falcon::net::GroupMember member;
    member.device_id = bob_;
    const GroupChange change = alice.store.add_member(home.group_id, member, alice_);
    EXPECT_FALSE(alice.broadcaster.broadcast(change));
}

/* ------------------------------------------------------------------ */
/* 扇出 → 副本收敛 → 重投去重（验收：去重处理）                          */
/* ------------------------------------------------------------------ */

TEST_F(GroupSyncTest, FanOutConvergesAndDedups)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& bob = mesh.add(bob_);
    Mesh::Node& carol = mesh.add(carol_);
    mesh.wire_all();

    alice.broadcaster.peer_online(bob_);
    alice.broadcaster.peer_online(carol_);
    bob.broadcaster.peer_online(alice_);
    bob.broadcaster.peer_online(carol_);
    carol.broadcaster.peer_online(alice_);
    carol.broadcaster.peer_online(bob_);

    // 入组：alice 本地 add（v2）→ 广播 → 两副本收敛
    const auto home = alice.store.create_group("home", alice_, "Alice");
    falcon::net::GroupMember bob_member;
    bob_member.device_id = bob_;
    bob_member.name = "Bob";
    alice.broadcaster.broadcast(alice.store.add_member(home.group_id, bob_member, alice_));

    falcon::net::DeviceGroupState snapshot;
    ASSERT_TRUE(bob.store.snapshot(home.group_id, snapshot));
    EXPECT_EQ(2, snapshot.version);
    ASSERT_EQ(2u, snapshot.members.size());
    ASSERT_TRUE(carol.store.snapshot(home.group_id, snapshot));
    EXPECT_EQ(2, snapshot.version);

    // 退出：bob 本地自退（v3，任意在册成员可发起）→ 广播 → 收敛
    const GroupChange leave = bob.store.remove_member(home.group_id, bob_, bob_);
    EXPECT_TRUE(bob.broadcaster.broadcast(leave));
    ASSERT_TRUE(alice.store.snapshot(home.group_id, snapshot));
    EXPECT_EQ(3, snapshot.version);
    ASSERT_EQ(1u, snapshot.members.size());
    ASSERT_TRUE(carol.store.snapshot(home.group_id, snapshot));
    EXPECT_EQ(3, snapshot.version);

    // 重投/旧包：接收端版本门去重（至少一次投递的幂等面）
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, carol.applier.receive(leave, bob_));
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, bob.applier.receive(leave, bob_));
    ASSERT_TRUE(carol.store.snapshot(home.group_id, snapshot));
    EXPECT_EQ(3, snapshot.version);
}

/* ------------------------------------------------------------------ */
/* 缺口：kGap → 向来源拉快照 → 补档后重投去重                            */
/* ------------------------------------------------------------------ */

TEST_F(GroupSyncTest, GapCatchesUpViaSnapshotAndDedupsAfterFill)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& bob = mesh.add(bob_);
    mesh.wire_all();

    // alice 建组（v1）；bob 上线先快照种子（v1），随后单条投递逐版入账
    const auto home = alice.store.create_group("home", alice_, "Alice");
    bob.broadcaster.peer_online(alice_);
    ASSERT_TRUE(alice.broadcaster.send_snapshot(bob_, home.group_id));

    falcon::net::GroupMember bob_member;
    bob_member.device_id = bob_;
    bob_member.name = "Bob";
    const GroupChange add_bob = alice.store.add_member(home.group_id, bob_member, alice_);
    ASSERT_EQ(2, add_bob.version);
    EXPECT_EQ(ApplyChangeStatus::kApplied, bob.applier.receive(add_bob, alice_));

    // alice 又推进（carol 入组 v3、bob 自退 v4）；投递丢失（模拟：不广播）
    falcon::net::GroupMember carol_member;
    carol_member.device_id = carol_;
    const GroupChange add_carol =
        alice.store.add_member(home.group_id, carol_member, alice_);
    ASSERT_EQ(3, add_carol.version);
    const GroupChange remove_bob =
        alice.store.remove_member(home.group_id, bob_, alice_);
    ASSERT_EQ(4, remove_bob.version);

    // bob 收到 v4：版本跳档 → kGap + 向来源拉快照（缝被布自动应答）
    EXPECT_EQ(ApplyChangeStatus::kGap, bob.applier.receive(remove_bob, alice_));
    // 补档已完成（v4 整表），重投 v4 → 去重（缺口已填平）
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, bob.applier.receive(remove_bob, alice_));
    falcon::net::DeviceGroupState snapshot;
    ASSERT_TRUE(bob.store.snapshot(home.group_id, snapshot));
    EXPECT_EQ(4, snapshot.version);
    ASSERT_EQ(2u, snapshot.members.size());
    EXPECT_EQ(carol_, snapshot.members[1].device_id);
}

TEST_F(GroupSyncTest, UnknownGroupSeedsViaSnapshot)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& eve = mesh.add(device_hex(0xE5));
    mesh.wire_all();

    const auto home = alice.store.create_group("home", alice_, "Alice");
    falcon::net::GroupMember bob_member;
    bob_member.device_id = bob_;
    const GroupChange add_bob = alice.store.add_member(home.group_id, bob_member, alice_);
    ASSERT_EQ(2, add_bob.version);

    // eve 无此组：kUnknownGroup → 快照种子 → 重投去重
    EXPECT_EQ(ApplyChangeStatus::kUnknownGroup, eve.applier.receive(add_bob, alice_));
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, eve.applier.receive(add_bob, alice_));
    falcon::net::DeviceGroupState snapshot;
    ASSERT_TRUE(eve.store.snapshot(add_bob.group_id, snapshot));
    EXPECT_EQ(2, snapshot.version);
}

TEST_F(GroupSyncTest, GapWithoutSourceOrRequesterSurfacesStatus)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& bob = mesh.add(bob_);
    Mesh::Node& carol = mesh.add(carol_);
    mesh.wire_all();

    const auto home = alice.store.create_group("home", alice_, "Alice");

    // 来源未知（from_peer 空）：不请求快照，kUnknownGroup 原样上抛
    falcon::net::GroupMember bob_member;
    bob_member.device_id = bob_;
    const GroupChange add_bob = alice.store.add_member(home.group_id, bob_member, alice_);
    EXPECT_EQ(ApplyChangeStatus::kUnknownGroup, bob.applier.receive(add_bob, ""));

    // 未注入补档缝：kGap 同样只上抛（carol v1 起步，直收 v3 跳版）
    carol.store.import_snapshot(alice.store.groups()[0]);
    carol.applier.set_snapshot_requester({});
    falcon::net::GroupMember carol_member;
    carol_member.device_id = carol_;
    const GroupChange add_carol =
        alice.store.add_member(home.group_id, carol_member, alice_);
    ASSERT_EQ(3, add_carol.version);
    falcon::net::GroupMember dave_member;
    dave_member.device_id = device_hex(0xD4);
    const GroupChange add_dave =
        alice.store.add_member(home.group_id, dave_member, alice_);
    ASSERT_EQ(4, add_dave.version);
    EXPECT_EQ(ApplyChangeStatus::kGap, carol.applier.receive(add_dave, alice_));
}

TEST_F(GroupSyncTest, SendSnapshotRequiresKnownGroup)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    int hits = 0;
    alice.broadcaster.set_snapshot_sink(
        [&](const std::string&, const DeviceGroupState&) { ++hits; });
    EXPECT_FALSE(alice.broadcaster.send_snapshot(bob_, "no-such-group"));
    const auto home = alice.store.create_group("home", alice_, "Alice");
    EXPECT_TRUE(alice.broadcaster.send_snapshot(bob_, home.group_id));
    EXPECT_EQ(1, hits);
}

} // namespace
} // namespace falcon::net
