//! Device group (DDC-007/007a): leaderless member-table replication plus
//! one-time signed invites.
//!
//! The behavioral core of DDC-007 is case MemberChangeConvergesWithoutCreatorOnline:
//! with the creator device offline, another member extends the member table
//! on its own replica, and both replicas converge to identical versioned
//! state — the property "the member table does not depend on any one
//! always-online master device".

#include <falcon/protocols/net/device_group.hpp>

#include <array>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using falcon::net::ApplyChangeStatus;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::GroupChange;
using falcon::net::GroupInvite;
using falcon::net::GroupInviteLedger;
using falcon::net::GroupMember;
using falcon::net::InviteIssueError;
using falcon::net::InviteRedeemStatus;
using falcon::net::SignedGroupInvite;

/// 固定种子 → Ed25519 密钥对（确定性；测试只依赖形状不依赖具体值）
bool make_identity(uint8_t tag,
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

struct MemberView {
    std::string device_id;
    std::string added_by;
    std::int64_t joined_at;

    bool operator==(const MemberView& o) const
    {
        return device_id == o.device_id && added_by == o.added_by
            && joined_at == o.joined_at;
    }
};

std::vector<MemberView> as_views(const std::vector<GroupMember>& members)
{
    std::vector<MemberView> out;
    for (const GroupMember& m : members) {
        out.push_back({m.device_id, m.added_by, m.joined_at});
    }
    return out;
}

/// 两个副本的收敛断言：版本一致 + 成员表逐字段一致
void expect_converged(const DeviceGroupState& a, const DeviceGroupState& b)
{
    EXPECT_EQ(a.version, b.version);
    EXPECT_EQ(a.group_id, b.group_id);
    EXPECT_EQ(a.name, b.name);
    ASSERT_EQ(a.members.size(), b.members.size());
    EXPECT_EQ(as_views(a.members), as_views(b.members));
}

class DeviceGroupTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        ASSERT_TRUE(make_identity(0xA1, alice_secret, alice_id));
        ASSERT_TRUE(make_identity(0xB2, bob_secret, bob_id));
        ASSERT_TRUE(make_identity(0xC3, carol_secret, carol_id));
    }

    std::array<uint8_t, 32> alice_secret{};
    std::array<uint8_t, 32> bob_secret{};
    std::array<uint8_t, 32> carol_secret{};
    std::string alice_id;
    std::string bob_id;
    std::string carol_id;
};

TEST_F(DeviceGroupTest, CreateGroupSeedsCreatorAtVersionOne)
{
    std::int64_t now = 1000;
    DeviceGroupStore store([&] { return now; });
    const DeviceGroupState state = store.create_group("home-nas", alice_id, "Alice");
    EXPECT_FALSE(state.group_id.empty());
    EXPECT_EQ("home-nas", state.name);
    EXPECT_EQ(1, state.version);
    ASSERT_EQ(std::size_t(1), state.members.size());
    EXPECT_EQ(alice_id, state.members[0].device_id);
    EXPECT_EQ("Alice", state.members[0].name);
    EXPECT_EQ(1000, state.members[0].joined_at);
    // 创建者自加入：邀入者即自己；组内没有任何主设备/所有者语义字段
    EXPECT_EQ(alice_id, state.members[0].added_by);

    DeviceGroupState snap;
    ASSERT_TRUE(store.snapshot(state.group_id, snap));
    expect_converged(state, snap);
    ASSERT_EQ(std::size_t(1), store.groups().size());
}

TEST_F(DeviceGroupTest, InvalidInputsRejected)
{
    DeviceGroupStore store;
    EXPECT_THROW(store.create_group("", alice_id, "Alice"), std::invalid_argument);
    EXPECT_THROW(store.create_group("home", "", "Alice"), std::invalid_argument);
    const DeviceGroupState g = store.create_group("home", alice_id, "Alice");

    GroupMember carol;
    carol.device_id = carol_id;
    carol.name = "Carol";
    EXPECT_THROW(store.add_member("no-such-group", carol, alice_id),
                 std::invalid_argument);
    // 非在册 actor（carol 尚未入组）不得发起成员变更
    EXPECT_THROW(store.add_member(g.group_id, carol, carol_id),
                 std::invalid_argument);
    EXPECT_THROW(store.add_member(g.group_id, carol, ""), std::invalid_argument);
    // 在册 actor 正常邀入
    EXPECT_EQ(2, store.add_member(g.group_id, carol, alice_id).version);
    // 同一成员重复加入
    EXPECT_THROW(store.add_member(g.group_id, carol, alice_id), std::invalid_argument);
    GroupMember empty;
    empty.device_id = "";
    EXPECT_THROW(store.add_member(g.group_id, empty, alice_id),
                 std::invalid_argument);

    GroupMember outsider;
    outsider.device_id = "not-a-member";
    EXPECT_THROW(store.remove_member(g.group_id, outsider.device_id, alice_id),
                 std::invalid_argument);
    EXPECT_EQ(3, store.remove_member(g.group_id, carol_id, alice_id).version);
    // 移除后：目标已不在册、原成员不再是合法 actor
    EXPECT_THROW(store.remove_member(g.group_id, carol_id, alice_id),
                 std::invalid_argument);
    EXPECT_THROW(store.remove_member(g.group_id, alice_id, carol_id),
                 std::invalid_argument);
    EXPECT_THROW(store.remove_member("no-such-group", alice_id, alice_id),
                 std::invalid_argument);
}

TEST_F(DeviceGroupTest, LocalOpsBumpVersionAndCarryActor)
{
    DeviceGroupStore store;
    const DeviceGroupState g = store.create_group("home", alice_id, "Alice");

    GroupMember bob;
    bob.device_id = bob_id;
    bob.name = "Bob";
    const GroupChange add = store.add_member(g.group_id, bob, alice_id);
    EXPECT_EQ(GroupChange::Op::kAdd, add.op);
    EXPECT_EQ(g.group_id, add.group_id);
    EXPECT_EQ(2, add.version);
    EXPECT_EQ(alice_id, add.actor_id);
    EXPECT_EQ(bob_id, add.member.device_id);
    EXPECT_EQ(alice_id, add.member.added_by);  // 空缺省由 actor 补齐

    DeviceGroupState snap;
    ASSERT_TRUE(store.snapshot(g.group_id, snap));
    EXPECT_EQ(2, snap.version);
    ASSERT_EQ(std::size_t(2), snap.members.size());

    const GroupChange rm = store.remove_member(g.group_id, bob_id, alice_id);
    EXPECT_EQ(GroupChange::Op::kRemove, rm.op);
    EXPECT_EQ(3, rm.version);
    EXPECT_EQ(bob_id, rm.member.device_id);
    EXPECT_TRUE(store.snapshot(g.group_id, snap));
    EXPECT_EQ(3, snap.version);
    ASSERT_EQ(std::size_t(1), snap.members.size());
}

/// DDC-007 行为核心：创建者离线，其余成员在各自副本上扩展成员表，
/// 变更按版本门传播后两副本收敛到一致状态
TEST_F(DeviceGroupTest, MemberChangeConvergesWithoutCreatorOnline)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g =
        alice_store.create_group("home", alice_id, "Alice");

    // 组员期：Alice 邀入 Bob（v2），Bob 的副本经快照种子到 v2
    GroupMember bob;
    bob.device_id = bob_id;
    bob.name = "Bob";
    ASSERT_EQ(2, alice_store.add_member(g.group_id, bob, alice_id).version);
    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));

    // Alice 掉线。Bob 在自己的副本上加 Carol——没有任何主设备参与。
    GroupMember carol;
    carol.device_id = carol_id;
    carol.name = "Carol";
    const GroupChange v3 = bob_store.add_member(g.group_id, carol, bob_id);
    ASSERT_EQ(3, v3.version);
    EXPECT_EQ(ApplyChangeStatus::kApplied,
              alice_store.apply_remote_change(v3));
    DeviceGroupState a;
    DeviceGroupState b;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, a));
    ASSERT_TRUE(bob_store.snapshot(g.group_id, b));
    expect_converged(a, b);
    ASSERT_EQ(std::size_t(3), a.members.size());

    // Bob 自退组（创建者仍离线），变更同样以版本门传播
    const GroupChange v4 = bob_store.remove_member(g.group_id, bob_id, bob_id);
    ASSERT_EQ(4, v4.version);
    EXPECT_EQ(ApplyChangeStatus::kApplied,
              alice_store.apply_remote_change(v4));
    ASSERT_TRUE(alice_store.snapshot(g.group_id, a));
    ASSERT_TRUE(bob_store.snapshot(g.group_id, b));
    expect_converged(a, b);
    // 成员表只剩 Alice + Carol：创建者离线/被移除都不阻塞成员表操作
    ASSERT_EQ(std::size_t(2), a.members.size());
    EXPECT_EQ(alice_id, a.members[0].device_id);
    EXPECT_EQ(carol_id, a.members[1].device_id);
    EXPECT_EQ(bob_id, a.members[1].added_by);
}

TEST_F(DeviceGroupTest, DuplicateAndStaleChangesAreIdempotent)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");
    // Bob 先入组（其副本种子到 v2）才有发起资格
    GroupMember bob;
    bob.device_id = bob_id;
    ASSERT_EQ(2, alice_store.add_member(g.group_id, bob, alice_id).version);
    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));

    GroupMember carol;
    carol.device_id = carol_id;
    const GroupChange v3 = bob_store.add_member(g.group_id, carol, bob_id);
    ASSERT_EQ(3, v3.version);
    EXPECT_EQ(ApplyChangeStatus::kApplied, alice_store.apply_remote_change(v3));
    // 同一变更重投：幂等忽略，成员表不变
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, alice_store.apply_remote_change(v3));
    DeviceGroupState a;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, a));
    EXPECT_EQ(3, a.version);
    ASSERT_EQ(std::size_t(3), a.members.size());
    // 陈旧版本的伪变更同样被版本门吞掉
    GroupChange stale = v3;
    stale.version = 2;
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, alice_store.apply_remote_change(stale));
    EXPECT_EQ(3, a.version);
}

TEST_F(DeviceGroupTest, GapDefersUntilSnapshotCatchesUp)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");

    // Carol 的基线停在 v1（Bob 入组前），落后整整一拍
    DeviceGroupState v1;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, v1));
    GroupMember bob;
    bob.device_id = bob_id;
    ASSERT_EQ(2, alice_store.add_member(g.group_id, bob, alice_id).version);

    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));
    DeviceGroupStore carol_store;
    ASSERT_TRUE(carol_store.import_snapshot(v1));

    GroupMember carol;
    carol.device_id = carol_id;
    const GroupChange v3 = bob_store.add_member(g.group_id, carol, bob_id);
    ASSERT_EQ(ApplyChangeStatus::kApplied, alice_store.apply_remote_change(v3));

    GroupMember dave;
    dave.device_id = "d" + bob_id.substr(1);  // 占位第四成员（非密钥持有者亦可记录）
    const GroupChange v4 = bob_store.add_member(g.group_id, dave, bob_id);
    ASSERT_EQ(4, v4.version);

    // Carol 直接收到 v4：跳档拒收（缺 v3 前置）
    EXPECT_EQ(ApplyChangeStatus::kGap, carol_store.apply_remote_change(v4));
    DeviceGroupState c;
    ASSERT_TRUE(carol_store.snapshot(g.group_id, c));
    EXPECT_EQ(1, c.version);  // 未入账未推进
    // 快照补齐后：迟到 v3 变成旧包幂等忽略，状态与 Bob 一致
    DeviceGroupState b;
    ASSERT_TRUE(bob_store.snapshot(g.group_id, b));
    ASSERT_TRUE(carol_store.import_snapshot(b));
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, carol_store.apply_remote_change(v3));
    ASSERT_TRUE(carol_store.snapshot(g.group_id, c));
    expect_converged(b, c);
}

TEST_F(DeviceGroupTest, SnapshotImportSeedsValidatesAndIgnoresStale)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");
    DeviceGroupState snap;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, snap));

    DeviceGroupStore fresh;
    EXPECT_TRUE(fresh.import_snapshot(snap));  // 未知组：种子
    EXPECT_FALSE(fresh.import_snapshot(snap));  // 同版本幂等忽略

    DeviceGroupState bogus = snap;
    bogus.name = "";
    EXPECT_FALSE(fresh.import_snapshot(bogus));
    bogus = snap;
    bogus.version = 0;
    EXPECT_FALSE(fresh.import_snapshot(bogus));
    bogus = snap;
    bogus.members.clear();
    EXPECT_FALSE(fresh.import_snapshot(bogus));
    bogus = snap;
    bogus.members.push_back(bogus.members[0]);  // 成员身份重复
    EXPECT_FALSE(fresh.import_snapshot(bogus));

    // 更低版本（旧快照）不回滚本地
    GroupMember bob;
    bob.device_id = bob_id;
    ASSERT_EQ(2, alice_store.add_member(g.group_id, bob, alice_id).version);
    DeviceGroupState newer;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, newer));
    DeviceGroupStore other;
    ASSERT_TRUE(other.import_snapshot(newer));
    EXPECT_FALSE(other.import_snapshot(snap));  // v1 旧快照
    DeviceGroupState kept;
    ASSERT_TRUE(other.snapshot(g.group_id, kept));
    EXPECT_EQ(2, kept.version);
}

TEST_F(DeviceGroupTest, LastMemberRemovalDissolvesGroup)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");
    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));

    // 本地路径：自退组即解散
    const GroupChange v2 = alice_store.remove_member(g.group_id, alice_id, alice_id);
    EXPECT_EQ(2, v2.version);
    DeviceGroupState gone;
    EXPECT_FALSE(alice_store.snapshot(g.group_id, gone));
    EXPECT_TRUE(alice_store.groups().empty());
    GroupMember bob;
    bob.device_id = bob_id;
    EXPECT_THROW(alice_store.add_member(g.group_id, bob, alice_id),
                 std::invalid_argument);

    // 远端路径：同一确定性规则在副本上生效
    EXPECT_EQ(ApplyChangeStatus::kApplied, bob_store.apply_remote_change(v2));
    EXPECT_TRUE(bob_store.groups().empty());
}

/* ------------------------------------------------------------------ */
/* 离线并发分叉（DDC-012）：同版本不同内容 → kFork，冲突可检测          */
/* ------------------------------------------------------------------ */

/// 分叉母题：两副本从共同 v2 出发离线各自 +1，互投对端变更即冲突
TEST_F(DeviceGroupTest, SameVersionDifferentContentDetectedAsFork)
{
    // 共同历史：alice 建组 v1 → 邀入 bob v2 → bob 快照种子同步到 v2
    //（种子在邀入之后取，已含 v2：bob 无需再入账该变更）
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");
    GroupMember bob_m;
    bob_m.device_id = bob_id;
    bob_m.name = "Bob";
    const GroupChange v2 = alice_store.add_member(g.group_id, bob_m, alice_id);
    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));
    ASSERT_EQ(2, bob_store.groups()[0].version);

    // 离线分叉：两侧都在 v3 各自邀入 carol，显示名不同 → 内容指纹必不同
    GroupMember carol_a;
    carol_a.device_id = carol_id;
    carol_a.name = "Carol-A";
    const GroupChange fork_a = alice_store.add_member(g.group_id, carol_a, alice_id);
    GroupMember carol_b;
    carol_b.device_id = carol_id;
    carol_b.name = "Carol-B";
    const GroupChange fork_b = bob_store.add_member(g.group_id, carol_b, bob_id);
    ASSERT_EQ(3, fork_a.version);
    ASSERT_EQ(3, fork_b.version);
    EXPECT_NE(falcon::net::change_identity(fork_a),
              falcon::net::change_identity(fork_b));

    // 互投：两侧都检出分叉，且不入账不推进版本（本地态原样保持）
    EXPECT_EQ(ApplyChangeStatus::kFork,
              bob_store.apply_remote_change(fork_a));
    EXPECT_EQ(ApplyChangeStatus::kFork,
              alice_store.apply_remote_change(fork_b));
    DeviceGroupState sa, sb;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, sa));
    ASSERT_TRUE(bob_store.snapshot(g.group_id, sb));
    EXPECT_EQ(3, sa.version);
    EXPECT_EQ(3, sb.version);
    EXPECT_EQ("Carol-A", sa.members[2].name);
    EXPECT_EQ("Carol-B", sb.members[2].name);
}

/// 指纹一致的同版本重投仍是幂等 kDuplicate（分叉检测不误伤去重语义）
TEST_F(DeviceGroupTest, SameVersionSameContentIsDuplicate)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");
    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));

    GroupMember carol;
    carol.device_id = carol_id;
    carol.name = "Carol";
    const GroupChange v2 = alice_store.add_member(g.group_id, carol, alice_id);
    EXPECT_EQ(ApplyChangeStatus::kApplied, bob_store.apply_remote_change(v2));
    // 同一变更重投（至少一次投递的重复面）：指纹一致 → 幂等去重
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, bob_store.apply_remote_change(v2));
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, bob_store.apply_remote_change(v2));

    // 本地操作的变更对象回投本端（origin 回声）同样按指纹幂等
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, alice_store.apply_remote_change(v2));
}

/// 指纹锚的生命周期：本地操作/远端入账记录；快照整表替换后未知；
/// 未知时同版本投递按保守 kDuplicate 处理（不误报分叉）
TEST_F(DeviceGroupTest, ChangeIdentityAnchorTracksApplyAndImport)
{
    DeviceGroupStore store;
    const DeviceGroupState g = store.create_group("home", alice_id, "Alice");
    GroupMember bob;
    bob.device_id = bob_id;
    const GroupChange v2 = store.add_member(g.group_id, bob, alice_id);
    EXPECT_EQ(falcon::net::change_identity(v2),
              store.last_change_identity(g.group_id));

    // 整表替换后指纹未知
    DeviceGroupStore mirror;
    DeviceGroupState snap;
    ASSERT_TRUE(store.snapshot(g.group_id, snap));
    ASSERT_TRUE(mirror.import_snapshot(snap));
    EXPECT_TRUE(mirror.last_change_identity(g.group_id).empty());
    EXPECT_EQ(falcon::net::change_identity(v2),
              store.last_change_identity(g.group_id));  // 原副本不受影响

    // 指纹未知的副本收到同版本投递：保守 kDuplicate（可检测面收窄，
    // 不产生假分叉；后续高版本变更照常入账并重建锚）
    EXPECT_EQ(ApplyChangeStatus::kDuplicate, mirror.apply_remote_change(v2));
    EXPECT_EQ(2, mirror.groups()[0].version);
}

/// 组解散清锚：解散后的组不存在指纹残留（副本两侧同一确定性规则）
TEST_F(DeviceGroupTest, ForkAnchorDiesWithGroup)
{
    DeviceGroupStore alice_store;
    const DeviceGroupState g = alice_store.create_group("home", alice_id, "Alice");
    DeviceGroupStore bob_store;
    DeviceGroupState seed;
    ASSERT_TRUE(alice_store.snapshot(g.group_id, seed));
    ASSERT_TRUE(bob_store.import_snapshot(seed));

    // bob 副本上仅 alice 一人：其自退（远端变更入账）即解散
    const GroupChange v2 =
        bob_store.remove_member(g.group_id, alice_id, alice_id);
    EXPECT_TRUE(bob_store.groups().empty());
    EXPECT_TRUE(bob_store.last_change_identity(g.group_id).empty());
    EXPECT_EQ(ApplyChangeStatus::kApplied, alice_store.apply_remote_change(v2));
    EXPECT_TRUE(alice_store.groups().empty());
    EXPECT_TRUE(alice_store.last_change_identity(g.group_id).empty());
}

/// 同版本快照导入：默认幂等忽略（持久化恢复的保守面）；显式允许 =
/// DDC-012 仲裁胜者整表替换（内容不同亦替换并清锚）
TEST_F(DeviceGroupTest, EqualVersionSnapshotImportIsExplicitOptIn)
{
    // 共同 v2 后两分支各推到 v3（同版本不同内容：显示名不同）
    DeviceGroupStore base;
    const DeviceGroupState g = base.create_group("home", alice_id, "Alice");
    GroupMember bob_m;
    bob_m.device_id = bob_id;
    const GroupChange v2 = base.add_member(g.group_id, bob_m, alice_id);
    DeviceGroupState seed;
    ASSERT_TRUE(base.snapshot(g.group_id, seed));

    DeviceGroupStore branch_a;
    ASSERT_TRUE(branch_a.import_snapshot(seed));
    DeviceGroupStore branch_b;
    ASSERT_TRUE(branch_b.import_snapshot(seed));
    GroupMember carol_a;
    carol_a.device_id = carol_id;
    carol_a.name = "Carol-A";
    const GroupChange fork_a = branch_a.add_member(g.group_id, carol_a, alice_id);
    GroupMember carol_b;
    carol_b.device_id = carol_id;
    carol_b.name = "Carol-B";
    const GroupChange fork_b = branch_b.add_member(g.group_id, carol_b, alice_id);
    ASSERT_EQ(3, fork_a.version);
    ASSERT_EQ(3, fork_b.version);
    DeviceGroupState snap_a, snap_b;
    ASSERT_TRUE(branch_a.snapshot(g.group_id, snap_a));
    ASSERT_TRUE(branch_b.snapshot(g.group_id, snap_b));

    // 仲裁面：持 branch_a 态的副本收到胜者表 snap_b（同版本）
    DeviceGroupStore target;
    ASSERT_TRUE(target.import_snapshot(snap_a));
    EXPECT_FALSE(target.import_snapshot(snap_b));  // 默认：同版本幂等忽略
    DeviceGroupState after;
    ASSERT_TRUE(target.snapshot(g.group_id, after));
    EXPECT_EQ("Carol-A", after.members[2].name);   // 原表未被动
    EXPECT_TRUE(target.import_snapshot(snap_b, true));  // 显式允许：整表替换
    ASSERT_TRUE(target.snapshot(g.group_id, after));
    EXPECT_EQ(3, after.version);
    EXPECT_EQ("Carol-B", after.members[2].name);
    EXPECT_TRUE(target.last_change_identity(g.group_id).empty());  // 锚已清
}

/* ------------------------------------------------------------------ */
/* 入组邀请（DDC-007a）                                                */
/* ------------------------------------------------------------------ */

class DeviceGroupInviteTest : public DeviceGroupTest {
protected:
    /// 每例现搭：Alice 建组并邀入 Bob（ledger 挂在 Alice 的副本上）
    void SetUp() override
    {
        DeviceGroupTest::SetUp();
        store = std::make_unique<DeviceGroupStore>([&] { return now; });
        const DeviceGroupState g = store->create_group("home", alice_id, "Alice");
        GroupMember bob;
        bob.device_id = bob_id;
        bob.name = "Bob";
        store->add_member(g.group_id, bob, alice_id);
        ledger = std::make_unique<GroupInviteLedger>(*store, [&] { return now; });
    }

    std::int64_t now = 1000;
    std::unique_ptr<DeviceGroupStore> store;
    std::unique_ptr<GroupInviteLedger> ledger;
};

TEST_F(DeviceGroupInviteTest, PayloadIsDeterministic)
{
    GroupInvite inv;
    inv.group_id = "dg0123456789abcdef";
    inv.code = "00112233445566778899aabbccddeeff";
    inv.issued_by = alice_id;
    inv.created_at = 1000;
    inv.expires_at = 4600;
    const auto p1 = falcon::net::make_invite_payload(inv);
    const auto p2 = falcon::net::make_invite_payload(inv);
    EXPECT_EQ(p1, p2);
    EXPECT_EQ(std::string("FGI1"),
              std::string(p1.begin(), p1.begin() + 4));
    // 任一字段变化都改变载荷（签名覆盖全部内容）
    GroupInvite other = inv;
    other.code[0] = other.code[0] == '0' ? '1' : '0';
    EXPECT_NE(p1, falcon::net::make_invite_payload(other));
    other = inv;
    other.expires_at += 1;
    EXPECT_NE(p1, falcon::net::make_invite_payload(other));
    other = inv;
    other.issued_by = bob_id;
    EXPECT_NE(p1, falcon::net::make_invite_payload(other));
}

TEST_F(DeviceGroupInviteTest, IssueRequiresMembershipAndKeyMatch)
{
    // 找回组 id
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;

    EXPECT_EQ(InviteIssueError::kUnknownGroup,
              ledger->issue_invite("no-such-group", alice_id, alice_secret, 60).error);
    // Carol 不在册：不可信成员不得签发
    EXPECT_EQ(InviteIssueError::kNotMember,
              ledger->issue_invite(gid, carol_id, carol_secret, 60).error);
    // 密钥与所声称身份不匹配（占有性证明失败）：冒 Bob 之名用 Alice 的钥匙
    EXPECT_EQ(InviteIssueError::kBadKey,
              ledger->issue_invite(gid, bob_id, alice_secret, 60).error);
    EXPECT_EQ(InviteIssueError::kBadKey,
              ledger->issue_invite(gid, alice_id, bob_secret, 60).error);
    EXPECT_THROW(ledger->issue_invite(gid, alice_id, alice_secret, 0),
                 std::invalid_argument);
    EXPECT_THROW(ledger->issue_invite(gid, alice_id, alice_secret, -5),
                 std::invalid_argument);

    // 在册成员 + 匹配私钥：签发成功，签发者字段自洽
    const auto ok = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(ok.ok());
    EXPECT_EQ(gid, ok.invite.invite.group_id);
    EXPECT_EQ(alice_id, ok.invite.invite.issued_by);
    EXPECT_EQ(alice_id, ok.invite.issuer_public_key);
    EXPECT_EQ(1000, ok.invite.invite.created_at);
    EXPECT_EQ(4600, ok.invite.invite.expires_at);
    EXPECT_EQ(std::size_t(32), ok.invite.invite.code.size());
    EXPECT_EQ(std::size_t(128), ok.invite.signature.size());
}

TEST_F(DeviceGroupInviteTest, RedeemAcceptsOnceThenRejectsReuse)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, bob_id, bob_secret, 3600);
    ASSERT_TRUE(issued.ok());

    EXPECT_EQ(InviteRedeemStatus::kAccepted, ledger->redeem_invite(issued.invite));
    // 一次性：同码第二次消费即拒（重放）
    EXPECT_EQ(InviteRedeemStatus::kUsed, ledger->redeem_invite(issued.invite));
}

TEST_F(DeviceGroupInviteTest, TamperedInviteFailsVerification)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    // 码被改一字（保持 hex 形状）：载荷失配 → 验签失败
    SignedGroupInvite tampered = issued.invite;
    tampered.invite.code[0] = tampered.invite.code[0] == '0' ? '1' : '0';
    EXPECT_EQ(InviteRedeemStatus::kBadSignature, ledger->redeem_invite(tampered));

    // 签名被改一字
    tampered = issued.invite;
    tampered.signature[0] = tampered.signature[0] == '0' ? '1' : '0';
    EXPECT_EQ(InviteRedeemStatus::kBadSignature, ledger->redeem_invite(tampered));

    // 公钥与签发者字段不一致：结构即拒
    tampered = issued.invite;
    tampered.issuer_public_key = bob_id;
    EXPECT_EQ(InviteRedeemStatus::kMalformed, ledger->redeem_invite(tampered));

    // 形状残缺 / hex 非法
    tampered = issued.invite;
    tampered.signature = "zz" + tampered.signature.substr(2);
    EXPECT_EQ(InviteRedeemStatus::kMalformed, ledger->redeem_invite(tampered));
    tampered = issued.invite;
    tampered.invite.code.clear();
    EXPECT_EQ(InviteRedeemStatus::kMalformed, ledger->redeem_invite(tampered));

    // 结构合法 + 签名有效，但码不是本台账签发的：同样拒收（一次性记账
    // 只认自己签发的码）
    SignedGroupInvite foreign;
    foreign.invite.group_id = gid;
    foreign.invite.code = "deadbeefdeadbeefdeadbeefdeadbeef";
    foreign.invite.issued_by = alice_id;
    foreign.invite.created_at = 1000;
    foreign.invite.expires_at = 4600;
    foreign.issuer_public_key = alice_id;
    std::array<uint8_t, 64> sig{};
    const auto payload = falcon::net::make_invite_payload(foreign.invite);
    ASSERT_TRUE(falcon::net::ed25519_sign(alice_secret, payload, sig));
    static const char* kDigits = "0123456789abcdef";
    for (uint8_t b : sig) {
        foreign.signature.push_back(kDigits[b >> 4]);
        foreign.signature.push_back(kDigits[b & 0x0f]);
    }
    EXPECT_EQ(InviteRedeemStatus::kMalformed, ledger->redeem_invite(foreign));
}

TEST_F(DeviceGroupInviteTest, ExpiredInviteCannotBeUsed)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    now = 4599;  // 有效期最后一瞬：仍可用
    EXPECT_EQ(InviteRedeemStatus::kAccepted, ledger->redeem_invite(issued.invite));

    const auto second = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(second.ok());
    EXPECT_EQ(4599 + 3600, second.invite.invite.expires_at);
    now = 4599 + 3600;  // now >= expires_at 即过期（边界当拍拒收）
    EXPECT_EQ(InviteRedeemStatus::kExpired, ledger->redeem_invite(second.invite));
    now = 9000;
    EXPECT_EQ(InviteRedeemStatus::kExpired, ledger->redeem_invite(second.invite));
}

TEST_F(DeviceGroupInviteTest, RevokedInviteCannotBeUsed)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    // 撤销者必须在册（DDC-009：任意可信成员可撤）；非成员撤不动
    EXPECT_FALSE(ledger->revoke_invite(issued.invite.invite.code, carol_id));
    EXPECT_FALSE(ledger->revoke_invite("no-such-code", alice_id));
    EXPECT_TRUE(ledger->revoke_invite(issued.invite.invite.code, bob_id));
    EXPECT_TRUE(ledger->revoke_invite(issued.invite.invite.code, alice_id));  // 幂等
    EXPECT_EQ(InviteRedeemStatus::kRevoked, ledger->redeem_invite(issued.invite));
}

TEST_F(DeviceGroupInviteTest, InviteDiesWhenIssuerRemoved)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    // Bob 签发的邀请；随后 Bob 被移出组
    const auto issued = ledger->issue_invite(gid, bob_id, bob_secret, 3600);
    ASSERT_TRUE(issued.ok());

    store->remove_member(gid, bob_id, alice_id);
    EXPECT_EQ(InviteRedeemStatus::kIssuerNotMember,
              ledger->redeem_invite(issued.invite));

    // 组整个解散（本地无此组）时同样拒收
    const auto another = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(another.ok());
    store->remove_member(gid, alice_id, alice_id);
    EXPECT_TRUE(store->groups().empty());
    EXPECT_EQ(InviteRedeemStatus::kUnknownGroup,
              ledger->redeem_invite(another.invite));
}

/* ------------------------------------------------------------------ */
/* 凭邀请入组（DDC-007b 模块级）                                        */
/* ------------------------------------------------------------------ */

TEST_F(DeviceGroupInviteTest, JoinWithValidInviteLandsInInvitedGroupOnly)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    // Bob 主持 Carol 凭邀请入组：入的是邀请所绑的组，actor=主持成员
    const falcon::net::InviteJoinResult joined = falcon::net::join_with_invite(
        *ledger, *store, issued.invite, bob_id, carol_id, carol_secret, "Carol");
    ASSERT_TRUE(joined.ok());
    EXPECT_EQ(GroupChange::Op::kAdd, joined.change.op);
    EXPECT_EQ(gid, joined.change.group_id);
    EXPECT_EQ(bob_id, joined.change.actor_id);
    EXPECT_EQ(carol_id, joined.change.member.device_id);
    EXPECT_EQ(bob_id, joined.change.member.added_by);

    DeviceGroupState g;
    ASSERT_TRUE(store->snapshot(gid, g));
    EXPECT_EQ(3, g.version);
    ASSERT_EQ(std::size_t(3), g.members.size());
    EXPECT_EQ(carol_id, g.members[2].device_id);

    // 别的组不受牵连：Alice 另建一组，Carol 不在其中
    const DeviceGroupState other = store->create_group("work", alice_id, "Alice");
    DeviceGroupState o;
    ASSERT_TRUE(store->snapshot(other.group_id, o));
    EXPECT_EQ(std::size_t(1), o.members.size());
    EXPECT_EQ(std::size_t(2), store->groups().size());
}

TEST_F(DeviceGroupInviteTest, JoinRejectsReplayAndInvalidInvites)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    ASSERT_TRUE(falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                              bob_id, carol_id, carol_secret)
                    .ok());
    // 重放两态：同设备再来 → 重入预检（kAlreadyMember，不触邀请层）；
    // 新设备持已烧之码 → 一次性层拒收（kUsed）。成员表都原地不动
    std::array<uint8_t, 32> dave_secret{};
    std::string dave_id;
    ASSERT_TRUE(make_identity(0xD4, dave_secret, dave_id));
    EXPECT_EQ(falcon::net::InviteJoinError::kAlreadyMember,
              falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                            bob_id, carol_id, carol_secret)
                  .error);
    EXPECT_EQ(falcon::net::InviteJoinError::kUsed,
              falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                            bob_id, dave_id, dave_secret)
                  .error);
    DeviceGroupState g;
    ASSERT_TRUE(store->snapshot(gid, g));
    EXPECT_EQ(3, g.version);
    ASSERT_EQ(std::size_t(3), g.members.size());

    // 篡改码：验签失败，无成员表变化，且真码未被烧掉
    const auto fresh = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(fresh.ok());
    SignedGroupInvite tampered = fresh.invite;
    tampered.invite.code[0] = tampered.invite.code[0] == '0' ? '1' : '0';
    EXPECT_EQ(falcon::net::InviteJoinError::kBadSignature,
              falcon::net::join_with_invite(*ledger, *store, tampered,
                                            bob_id, dave_id, dave_secret)
                  .error);
    DeviceGroupState g2;
    ASSERT_TRUE(store->snapshot(gid, g2));
    EXPECT_EQ(3, g2.version);
    // 同一真码随后仍可用（篡改尝试不消费）：dave 走完入组
    EXPECT_TRUE(falcon::net::join_with_invite(*ledger, *store, fresh.invite,
                                              bob_id, dave_id, dave_secret)
                    .ok());
    DeviceGroupState g3;
    ASSERT_TRUE(store->snapshot(gid, g3));
    EXPECT_EQ(4, g3.version);
    ASSERT_EQ(std::size_t(4), g3.members.size());
    EXPECT_EQ(dave_id, g3.members[3].device_id);
}

TEST_F(DeviceGroupInviteTest, JoinRejectsBadIdentityAndKeepsCodeUsable)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    // 冒 Carol 之名用 Alice 的钥匙：占有性证明失败，且不烧码
    EXPECT_EQ(falcon::net::InviteJoinError::kBadKey,
              falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                            bob_id, carol_id, alice_secret)
                  .error);
    // 同一码随后由真 Carol 用对：仍然可用
    EXPECT_TRUE(falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                              bob_id, carol_id, carol_secret)
                    .ok());
}

TEST_F(DeviceGroupInviteTest, JoinRejectsAlreadyMemberAndHostNotMember)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    // 重入拒绝（Bob 已在组），且不烧码
    EXPECT_EQ(falcon::net::InviteJoinError::kAlreadyMember,
              falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                            alice_id, bob_id, bob_secret)
                  .error);
    // 主持成员不在册（Carol 尚未入组不得主持）
    EXPECT_EQ(falcon::net::InviteJoinError::kHostNotMember,
              falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                            carol_id, carol_id, carol_secret)
                  .error);
    // 预检失败都没烧码：随后正常入组仍一次成功
    EXPECT_TRUE(falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                              bob_id, carol_id, carol_secret)
                    .ok());
}

TEST_F(DeviceGroupInviteTest, JoinHonoursExpiryAndIssuerRemoval)
{
    ASSERT_EQ(std::size_t(1), store->groups().size());
    const std::string gid = store->groups()[0].group_id;
    const auto issued = ledger->issue_invite(gid, alice_id, alice_secret, 3600);
    ASSERT_TRUE(issued.ok());

    now = 100000;  // 远超 expires_at（1000 + 3600）
    EXPECT_EQ(falcon::net::InviteJoinError::kExpired,
              falcon::net::join_with_invite(*ledger, *store, issued.invite,
                                            bob_id, carol_id, carol_secret)
                  .error);
    DeviceGroupState g;
    ASSERT_TRUE(store->snapshot(gid, g));
    EXPECT_EQ(2, g.version);  // 拒收未入账

    // 签发者被移除：其未消费邀请即死
    const auto fresh = ledger->issue_invite(gid, bob_id, bob_secret, 3600);
    ASSERT_TRUE(fresh.ok());
    store->remove_member(gid, bob_id, alice_id);
    EXPECT_EQ(falcon::net::InviteJoinError::kIssuerNotMember,
              falcon::net::join_with_invite(*ledger, *store, fresh.invite,
                                            alice_id, carol_id, carol_secret)
                  .error);
}

} // namespace
