/**
 * @file permission_sync_test.cpp
 * @brief 授权变更同步（DDC-010 模块级）：广播/去重/撤销收敛/缺口补档用例
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include <falcon/protocols/net/permission_sync.hpp>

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
        DevicePermissionStore perms{[] { return 1000; }};
        PermissionChangeBroadcaster broadcaster{perms};
        PermissionChangeApplier applier{perms};

        explicit Node(const std::string& node_id) : id(node_id)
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
                [this, from](const std::string& peer,
                             const PermissionChange& change) {
                    by_id.at(peer)->applier.receive(change, from);
                });
            node->broadcaster.set_snapshot_sink(
                [this](const std::string& peer,
                       const DevicePermissionStore::Snapshot& snap) {
                    by_id.at(peer)->applier.receive_snapshot(snap);
                });
            node->applier.set_snapshot_requester(
                [this, from](const std::string& source) {
                    by_id.at(source)->broadcaster.send_snapshot(from);
                });
        }
    }
};

class PermissionSyncTest : public ::testing::Test {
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
/* 广播：在线同伴收到带版本的变更，离线跳过、actor 不回声               */
/* ------------------------------------------------------------------ */

TEST_F(PermissionSyncTest, BroadcastReachesOnlinePeersOnly)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& bob = mesh.add(bob_);
    Mesh::Node& carol = mesh.add(carol_);
    mesh.wire_all();

    alice.broadcaster.peer_online(alice_);  // actor 在名册里也不回声
    alice.broadcaster.peer_online(bob_);
    alice.broadcaster.peer_online(carol_);

    std::vector<std::string> delivered;
    alice.broadcaster.set_change_sink(
        [&](const std::string& peer, const PermissionChange&) {
            delivered.push_back(peer);
        });

    const PermissionChange grant =
        alice.perms.grant(bob_, DeviceCapability::kFileTransfer, alice_);
    EXPECT_TRUE(alice.broadcaster.broadcast(grant));
    // 集合断言（名册为 set）：恰为 bob + carol，actor 不回声
    ASSERT_EQ(2u, delivered.size());
    EXPECT_EQ(bob_, delivered[0]);
    EXPECT_EQ(carol_, delivered[1]);

    // 零在线同伴：false；离线同伴不再收到
    alice.broadcaster.peer_offline(bob_);
    alice.broadcaster.peer_offline(carol_);
    EXPECT_FALSE(alice.broadcaster.broadcast(grant));
    EXPECT_EQ(2u, delivered.size());
}

TEST_F(PermissionSyncTest, BroadcastWithoutSinkReturnsFalse)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    const PermissionChange grant =
        alice.perms.grant(bob_, DeviceCapability::kFileTransfer, alice_);
    EXPECT_FALSE(alice.broadcaster.broadcast(grant));
}

/* ------------------------------------------------------------------ */
/* 扇出 → 副本收敛：撤销传播后各副本 check() 即刻翻 false（DDC-010     */
/* 验收前半句的模块级钉子）                                            */
/* ------------------------------------------------------------------ */

TEST_F(PermissionSyncTest, RevokePropagatesAndReplicaChecksFlipFalse)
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

    // 授予 bob 传送（v1）→ 两副本收敛，check 全绿（其余能力仍 default-deny）
    const PermissionChange grant = alice.perms.grant(
        bob_, DeviceCapability::kFileTransfer, alice_);
    ASSERT_EQ(1, grant.version);
    EXPECT_TRUE(alice.broadcaster.broadcast(grant));
    for (Mesh::Node* node : {&bob, &carol}) {
        EXPECT_EQ(1, node->perms.snapshot().version);
        EXPECT_TRUE(node->perms.check(bob_, DeviceCapability::kFileTransfer));
        EXPECT_FALSE(node->perms.check(bob_, DeviceCapability::kSync));
    }

    // 撤销（v2）→ 广播 → 各副本 check() 即刻翻 false
    const PermissionChange revoke =
        alice.perms.revoke(bob_, DeviceCapability::kFileTransfer, alice_);
    ASSERT_EQ(2, revoke.version);
    EXPECT_TRUE(alice.broadcaster.broadcast(revoke));
    for (Mesh::Node* node : {&bob, &carol}) {
        EXPECT_EQ(2, node->perms.snapshot().version);
        EXPECT_FALSE(node->perms.check(bob_, DeviceCapability::kFileTransfer));
    }

    // 重投/旧包：接收端版本门去重，版本不再动
    EXPECT_EQ(ApplyPermissionStatus::kDuplicate,
              carol.applier.receive(grant, alice_));
    ASSERT_EQ(2, carol.perms.snapshot().version);
}

/* ------------------------------------------------------------------ */
/* 缺口：kGap → 向来源拉快照 → 补档后重投去重（撤销链丢包也能收敛）     */
/* ------------------------------------------------------------------ */

TEST_F(PermissionSyncTest, GapCatchesUpViaSnapshotAndDedupsAfterFill)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& bob = mesh.add(bob_);
    mesh.wire_all();

    // bob 先快照种子（alice 授予 bob 自己 v1，恰与 bob 无关也能整表入账）
    const PermissionChange grant_bob =
        alice.perms.grant(bob_, DeviceCapability::kFileTransfer, alice_);
    ASSERT_TRUE(alice.broadcaster.send_snapshot(bob_));
    ASSERT_EQ(1, bob.perms.snapshot().version);

    // alice 又推进两版且不广播（模拟投递丢失）：授予 carol v2、撤销 carol v3
    const PermissionChange grant_carol =
        alice.perms.grant(carol_, DeviceCapability::kSync, alice_);
    ASSERT_EQ(2, grant_carol.version);
    const PermissionChange revoke_carol =
        alice.perms.revoke(carol_, DeviceCapability::kSync, alice_);
    ASSERT_EQ(3, revoke_carol.version);

    // bob 收到 v3：版本跳档 → kGap + 向来源拉快照（缝被布自动应答）
    EXPECT_EQ(ApplyPermissionStatus::kGap,
              bob.applier.receive(revoke_carol, alice_));
    // 补档已完成（v3 整表），重投 v3 → 去重（缺口已填平）
    EXPECT_EQ(ApplyPermissionStatus::kDuplicate,
              bob.applier.receive(revoke_carol, alice_));
    const auto snap = bob.perms.snapshot();
    ASSERT_EQ(3, snap.version);
    ASSERT_EQ(1u, snap.grants.size());
    EXPECT_EQ(bob_, snap.grants[0].peer_id);  // carol 的授予已被撤销冲掉
}

TEST_F(PermissionSyncTest, MalformedDoesNotAdvanceOrRequestSnapshot)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& carol = mesh.add(carol_);
    mesh.wire_all();

    // carol 种子到 v1（bob 持同步授权），请求计数清零基线
    const PermissionChange grant_bob =
        alice.perms.grant(bob_, DeviceCapability::kSync, alice_);
    ASSERT_TRUE(carol.applier.receive_snapshot(alice.perms.snapshot()));
    int requests = 0;
    carol.applier.set_snapshot_requester(
        [&requests](const std::string&) { ++requests; });

    // 伪造 v2 = 重复授予 bob 已持有的授权（版本门过、链自洽不过）→
    // kMalformed：不推进版本、不拉快照（分歧链补档不可解）
    PermissionChange forged = grant_bob;
    forged.version = 2;
    EXPECT_EQ(ApplyPermissionStatus::kMalformed,
              carol.applier.receive(forged, alice_));
    EXPECT_EQ(0, requests);
    EXPECT_EQ(1, carol.perms.snapshot().version);

    // 来源未知（from_peer 空）的真缺口：不请求，kGap 原样上抛
    const PermissionChange grant_carol =
        alice.perms.grant(carol_, DeviceCapability::kStorageBrowse, alice_);
    ASSERT_EQ(2, grant_carol.version);
    const PermissionChange grant_dave =
        alice.perms.grant(device_hex(0xD4), DeviceCapability::kNasTaskManage,
                          alice_);
    ASSERT_EQ(3, grant_dave.version);
    EXPECT_EQ(ApplyPermissionStatus::kGap, carol.applier.receive(grant_dave, ""));
    EXPECT_EQ(0, requests);
}

/* ------------------------------------------------------------------ */
/* 快照种子与幂等：空表合法、落后副本被替换、不落后副本忽略             */
/* ------------------------------------------------------------------ */

TEST_F(PermissionSyncTest, ReceiveSnapshotSeedsAndIgnoresStale)
{
    Mesh mesh;
    Mesh::Node& alice = mesh.add(alice_);
    Mesh::Node& eve = mesh.add(device_hex(0xE5));
    Mesh::Node& bob = mesh.add(bob_);

    // 空表（v0）也照发：default-deny 起点是合法种子
    int hits = 0;
    alice.broadcaster.set_snapshot_sink(
        [&](const std::string&, const DevicePermissionStore::Snapshot&) {
            ++hits;
        });
    EXPECT_TRUE(alice.broadcaster.send_snapshot(eve.id));
    EXPECT_EQ(1, hits);

    // 授予后快照 = 种子：eve 收到即看见授权；同快照重收幂等 false
    const PermissionChange grant =
        alice.perms.grant(bob_, DeviceCapability::kFileTransfer, alice_);
    const auto snap_v1 = alice.perms.snapshot();
    ASSERT_EQ(1, snap_v1.version);
    EXPECT_TRUE(eve.applier.receive_snapshot(snap_v1));
    EXPECT_TRUE(eve.perms.check(bob_, DeviceCapability::kFileTransfer));
    EXPECT_FALSE(eve.applier.receive_snapshot(snap_v1));

    // eve 本地推进超过快照：旧快照不再覆盖（撤销传播不回退本地事实）
    const PermissionChange eve_grant =
        eve.perms.grant(carol_, DeviceCapability::kSync, eve.id);
    ASSERT_EQ(2, eve_grant.version);
    EXPECT_FALSE(eve.applier.receive_snapshot(snap_v1));
    EXPECT_TRUE(eve.perms.check(carol_, DeviceCapability::kSync));
}

} // namespace
} // namespace falcon::net
