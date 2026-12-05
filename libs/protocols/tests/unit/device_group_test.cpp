//! Device group (DDC-007/007a): leaderless member-table replication plus
//! one-time signed invites.
//!
//! The behavioral core of DDC-007 is case MemberChangeConvergesWithoutCreatorOnline:
//! with the creator device offline, another member extends the member table
//! on its own replica, and both replicas converge to identical versioned
//! state — the property "the member table does not depend on any one
//! always-online master device".

#include <falcon/protocols/net/device_group.hpp>

#include <falcon/protocols/net/device_id.hpp>

#include <array>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using falcon::net::ApplyChangeStatus;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::GroupChange;
using falcon::net::GroupMember;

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

} // namespace
