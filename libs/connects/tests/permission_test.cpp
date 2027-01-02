// DLC-077：能力授权与权限同步回归。
// 验收：仅授予传文件时拒绝浏览和任务控制，撤销送达后拒绝后续调用。
#include <falcon/connects/permission.hpp>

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

}  // namespace

TEST(ConnectsPermissionTest, FileTransferGrantDoesNotImplyBrowseOrControl) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto& carol = ids[2].public_key;

    connects::PermissionRecord record;
    ASSERT_TRUE(hub.grant(alice, bob, connects::Capability::kFileTransfer,
                          record));
    EXPECT_TRUE(verify_permission_record(record));
    EXPECT_EQ(record.kind, connects::PermissionRecordKind::kGrant);

    EXPECT_TRUE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kBrowse));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kTaskControl));
    EXPECT_FALSE(hub.authorize(
        alice, bob,
        connects::Capability::kFileTransfer | connects::Capability::kBrowse));
    EXPECT_FALSE(hub.authorize(alice, carol,
                               connects::Capability::kFileTransfer));
}

TEST(ConnectsPermissionTest, RevocationPropagatesAndDeniesLaterCalls) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto& carol = ids[2].public_key;

    connects::PermissionRecord grant;
    ASSERT_TRUE(hub.grant(alice, bob,
                          connects::Capability::kFileTransfer
                              | connects::Capability::kTaskControl,
                          grant));
    ASSERT_TRUE(hub.authorize(alice, bob, connects::Capability::kTaskControl));

    connects::PermissionRecord revoke;
    ASSERT_TRUE(hub.revoke(alice, bob, revoke));
    EXPECT_EQ(revoke.kind, connects::PermissionRecordKind::kRevoke);
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kBrowse));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kTaskControl));

    // 撤销已送达所有在线节点；旧授权记录重放不得恢复权限。
    EXPECT_FALSE(hub.apply_record(carol, grant));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));
}

TEST(ConnectsPermissionTest, NonMemberIssuerCannotGrant) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto outsider = make_identity();

    connects::PermissionRecord record;
    ASSERT_TRUE(make_permission_record(outsider,
                                       connects::PermissionRecordKind::kGrant,
                                       bob, connects::Capability::kFileTransfer,
                                       1, record));
    EXPECT_TRUE(verify_permission_record(record));
    EXPECT_FALSE(hub.apply_record(alice, record));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));
}

TEST(ConnectsPermissionTest, TamperedCapabilityIsRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;

    connects::PermissionRecord record;
    ASSERT_TRUE(make_permission_record(ids[0],
                                       connects::PermissionRecordKind::kGrant,
                                       bob, connects::Capability::kFileTransfer,
                                       1, record));
    record.capabilities = connects::Capability::kTaskControl;
    EXPECT_FALSE(verify_permission_record(record));
    EXPECT_FALSE(hub.apply_record(alice, record));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kTaskControl));
}

TEST(ConnectsPermissionTest, GroupRemovalRevokesEffectivePermission) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;

    connects::PermissionRecord grant;
    ASSERT_TRUE(hub.grant(alice, bob, connects::Capability::kFileTransfer,
                          grant));
    ASSERT_TRUE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));

    connects::GroupRecord removal;
    ASSERT_TRUE(hub.group().issue_removal(alice, bob, removal));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));
    ASSERT_TRUE(hub.group().set_online(bob, true));
    EXPECT_FALSE(hub.authorize(alice, bob, connects::Capability::kFileTransfer));
}

TEST(ConnectsPermissionTest, InvalidKindVersionAndIssuerAreRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity()};
    connects::PermissionHub hub(ids);
    const auto& alice = ids[0].public_key;
    const auto& bob = ids[1].public_key;
    const auto invalid_kind = static_cast<connects::PermissionRecordKind>(99);

    connects::PermissionRecord record;
    EXPECT_FALSE(connects::make_permission_record(
        ids[0], invalid_kind, bob, connects::Capability::kFileTransfer, 1, record));
    EXPECT_FALSE(connects::verify_permission_record(record));

    connects::PermissionRecord grant;
    ASSERT_TRUE(hub.grant(alice, bob, connects::Capability::kFileTransfer, grant));
    auto bad_version = grant;
    bad_version.version += 1;
    EXPECT_FALSE(connects::verify_permission_record(bad_version));
    auto bad_kind = grant;
    bad_kind.kind = invalid_kind;
    EXPECT_FALSE(connects::verify_permission_record(bad_kind));

    connects::GroupPublicKey stranger{};
    stranger.fill(0x7f);
    connects::PermissionRecord denied;
    EXPECT_FALSE(hub.grant(stranger, bob, connects::Capability::kFileTransfer, denied));
    EXPECT_FALSE(hub.grant(alice, bob, connects::Capability::kNone, denied));
}
