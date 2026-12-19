// DLC-091：代取租约过期与续期回归。
// 验收：模拟时钟验证有效进度下可有限续期，撤权、超时后拒绝旧租约并使用新 ID 重派。
#include <falcon/connects/delegation.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace connects = falcon::connects;

namespace {

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

std::pair<std::shared_ptr<std::int64_t>, std::function<std::int64_t()>>
make_clock(std::int64_t start_ms) {
    auto now = std::make_shared<std::int64_t>(start_ms);
    return {now, [now] { return *now; }};
}

}  // namespace

TEST(ConnectsDelegationRenewalTest, ValidProgressAllowsLimitedRenewals) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));

    auto [clock, now] = make_clock(9000000);
    connects::DelegatedFetchAuthority authority(
        permissions, std::chrono::milliseconds(1000), now);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(requester, assistant, {"renew-scope", 0, 100},
                              lease),
              connects::ClaimStatus::kOk);
    const auto original_expiry = lease.expires_at_ms;

    *clock += 400;
    connects::FetchLease renewed;
    ASSERT_EQ(authority.renew(assistant, lease.lease_id, 25, renewed),
              connects::RenewStatus::kOk);
    EXPECT_EQ(renewed.completed_bytes, 25u);
    EXPECT_EQ(renewed.renewals, 1);
    EXPECT_GT(renewed.expires_at_ms, original_expiry);

    *clock += 600;
    connects::FetchLease renewed_again;
    ASSERT_EQ(authority.renew(assistant, lease.lease_id, 50, renewed_again),
              connects::RenewStatus::kOk);
    EXPECT_EQ(renewed_again.renewals, connects::kMaxFetchRenewals);

    connects::FetchLease beyond_limit;
    EXPECT_EQ(authority.renew(assistant, lease.lease_id, 75, beyond_limit),
              connects::RenewStatus::kRenewalLimitReached);
}

TEST(ConnectsDelegationRenewalTest, RevocationPermanentlyInvalidatesOldLease) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));

    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchScope scope{"revoke-scope", 0, 64};
    connects::FetchLease old_lease;
    ASSERT_EQ(authority.claim(requester, assistant, scope, old_lease),
              connects::ClaimStatus::kOk);

    connects::PermissionRecord revoke;
    ASSERT_TRUE(permissions.revoke(requester, assistant, revoke));
    connects::FetchLease renewed;
    EXPECT_EQ(authority.renew(assistant, old_lease.lease_id, 16, renewed),
              connects::RenewStatus::kNotAuthorized);
    EXPECT_FALSE(authority.is_authorized(assistant, old_lease.lease_id));

    connects::FetchLease blocked;
    EXPECT_EQ(authority.claim(requester, assistant, scope, blocked),
              connects::ClaimStatus::kNotAuthorized);

    connects::PermissionRecord regrant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer,
                                  regrant));
    EXPECT_FALSE(authority.is_authorized(assistant, old_lease.lease_id))
        << "重授权限不得复活已撤销租约";

    connects::FetchLease new_lease;
    ASSERT_EQ(authority.claim(requester, assistant, scope, new_lease),
              connects::ClaimStatus::kOk);
    EXPECT_GT(new_lease.lease_id, old_lease.lease_id);
    EXPECT_TRUE(authority.is_authorized(assistant, new_lease.lease_id));
}

TEST(ConnectsDelegationRenewalTest, ExpiredLeaseRejectedAndReassignedWithNewId) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));

    auto [clock, now] = make_clock(11000000);
    connects::DelegatedFetchAuthority authority(
        permissions, std::chrono::milliseconds(500), now);
    connects::FetchScope scope{"expire-scope", 0, 32};
    connects::FetchLease old_lease;
    ASSERT_EQ(authority.claim(requester, assistant, scope, old_lease),
              connects::ClaimStatus::kOk);

    *clock += 501;
    connects::FetchLease renewed;
    EXPECT_EQ(authority.renew(assistant, old_lease.lease_id, 8, renewed),
              connects::RenewStatus::kExpired);
    EXPECT_FALSE(authority.is_authorized(assistant, old_lease.lease_id));

    connects::FetchLease new_lease;
    ASSERT_EQ(authority.claim(requester, assistant, scope, new_lease),
              connects::ClaimStatus::kOk);
    EXPECT_GT(new_lease.lease_id, old_lease.lease_id);
    EXPECT_TRUE(authority.is_authorized(assistant, new_lease.lease_id));
}

TEST(ConnectsDelegationRenewalTest, InvalidProgressCannotExtendLease) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));

    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(requester, assistant, {"progress-scope", 0, 32},
                              lease),
              connects::ClaimStatus::kOk);

    connects::FetchLease renewed;
    EXPECT_EQ(authority.renew(assistant, lease.lease_id, 0, renewed),
              connects::RenewStatus::kInvalidProgress);
    EXPECT_EQ(authority.renew(assistant, lease.lease_id, 33, renewed),
              connects::RenewStatus::kInvalidProgress);
    ASSERT_EQ(authority.renew(assistant, lease.lease_id, 16, renewed),
              connects::RenewStatus::kOk);
    EXPECT_EQ(authority.renew(assistant, lease.lease_id, 8, renewed),
              connects::RenewStatus::kInvalidProgress);
}
