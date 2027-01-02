// DLC-076：组成员与撤销传播回归。
// 验收：三个无账号节点中首个节点离线后其余两台仍可工作，收到移除记录后旧成员不能重新发起同步。
#include <falcon/connects/group.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

namespace connects = falcon::connects;

namespace {

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

std::vector<std::uint8_t> payload(std::uint8_t fill) {
    return std::vector<std::uint8_t>{fill, 0x01, 0x02, 0x03};
}

}  // namespace

TEST(ConnectsGroupTest, ThreeNodesContinueWhenFirstOffline) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::GroupMembershipHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto& carol = ids[2].public_key;

    ASSERT_TRUE(hub.set_online(alice, false));
    EXPECT_FALSE(hub.is_online(alice));
    EXPECT_TRUE(hub.can_sync(bob, carol));

    EXPECT_EQ(hub.broadcast_sync(bob, payload(0xB0)), 1u);
    EXPECT_EQ(hub.delivery_count(carol), 1u);
    EXPECT_EQ(hub.broadcast_sync(carol, payload(0xC0)), 1u);
    EXPECT_EQ(hub.delivery_count(bob), 1u);
    EXPECT_EQ(hub.broadcast_sync(alice, payload(0xA0)), 0u);
}

TEST(ConnectsGroupTest, RemovalPropagatesAndRevokesOldMemberSync) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::GroupMembershipHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto& carol = ids[2].public_key;

    ASSERT_TRUE(hub.set_online(alice, false));
    connects::GroupRecord removal;
    ASSERT_TRUE(hub.issue_removal(bob, alice, removal));
    EXPECT_EQ(removal.kind, connects::GroupRecordKind::kRemove);
    EXPECT_TRUE(verify_group_record(removal));

    EXPECT_FALSE(hub.roster(bob).is_member(alice));
    EXPECT_FALSE(hub.roster(carol).is_member(alice));
    EXPECT_TRUE(hub.roster(alice).is_member(bob)) << "离线节点未收到撤销记录";

    ASSERT_TRUE(hub.set_online(alice, true));
    EXPECT_FALSE(hub.can_sync(alice, bob));
    EXPECT_EQ(hub.broadcast_sync(alice, payload(0xA1)), 0u)
        << "旧成员恢复在线后不得重新发起同步";

    EXPECT_EQ(hub.broadcast_sync(bob, payload(0xB1)), 1u);
    EXPECT_EQ(hub.broadcast_sync(carol, payload(0xC1)), 1u);
}

TEST(ConnectsGroupTest, TamperedRemovalIsRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::GroupMembershipHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;

    connects::GroupRecord record;
    ASSERT_TRUE(make_group_record(ids[2], connects::GroupRecordKind::kRemove,
                                  bob, 1, record));
    record.subject_public_key = alice;  // 签名不再匹配
    EXPECT_FALSE(verify_group_record(record));
    EXPECT_FALSE(hub.apply_record(bob, record));
    EXPECT_TRUE(hub.roster(bob).is_member(alice));
}

TEST(ConnectsGroupTest, RosterExposesMemberListAndReturnsEmptyForUnknownKey) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity()};
    connects::GroupMembershipHub hub(ids);
    const auto& alice = ids[0].public_key;
    EXPECT_TRUE(hub.roster(alice).is_member(alice));
    EXPECT_EQ(hub.roster(alice).members().size(), 2u);
    EXPECT_EQ(hub.roster(alice).members().front(), alice);

    connects::GroupPublicKey stranger{};
    stranger.fill(0x7f);
    const auto& empty = hub.roster(stranger);
    EXPECT_FALSE(empty.is_local(stranger));
    EXPECT_FALSE(empty.can_sync(stranger));
    EXPECT_TRUE(empty.is_member(connects::GroupPublicKey{}));
    EXPECT_EQ(empty.members().size(), 1u);
}

TEST(ConnectsGroupTest, ReplayedRemovalRecordIsRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::GroupMembershipHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto& carol = ids[2].public_key;

    connects::GroupRecord record;
    ASSERT_TRUE(make_group_record(ids[1], connects::GroupRecordKind::kRemove,
                                  alice, 1, record));
    ASSERT_TRUE(hub.apply_record(bob, record));
    ASSERT_FALSE(hub.roster(carol).is_member(alice));

    // 同一签发者、同一序号重放：验签仍通过，但名册按序号拒绝。
    EXPECT_TRUE(verify_group_record(record));
    EXPECT_FALSE(hub.apply_record(carol, record));
}

TEST(ConnectsGroupTest, InvalidRecordFieldsAndRemovalSubjectAreRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    connects::GroupRecord record;

    EXPECT_FALSE(make_group_record(ids[0], connects::GroupRecordKind::kAdd,
                                   bob, 0, record));
    EXPECT_FALSE(make_group_record(ids[0],
                                   static_cast<connects::GroupRecordKind>(99),
                                   bob, 1, record));

    ASSERT_TRUE(make_group_record(ids[0], connects::GroupRecordKind::kAdd,
                                  bob, 1, record));
    auto bad_version = record;
    bad_version.version = 0;
    EXPECT_FALSE(verify_group_record(bad_version));

    connects::GroupMembershipHub hub(ids);
    connects::GroupRecord removal;
    EXPECT_FALSE(hub.issue_removal(alice, connects::GroupPublicKey{}, removal));
}
