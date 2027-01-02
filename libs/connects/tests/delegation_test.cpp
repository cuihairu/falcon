// DLC-090：受授权的单区间代取回归。
// 验收：仅显式授权的可信助手能领取范围，不携带原始 Cookie、认证头或账号凭据。
#include <falcon/connects/delegation.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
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

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return text;
}

}  // namespace

TEST(ConnectsDelegationTest, OnlyExplicitlyAuthorizedAssistantCanClaim) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;
    const auto& stranger = ids[2].public_key;

    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));

    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchScope scope{"opaque-scope-digest", 4096, 1024};
    connects::FetchLease lease;
    EXPECT_EQ(authority.claim(requester, assistant, scope, lease),
              connects::ClaimStatus::kOk);

    connects::FetchLease denied;
    EXPECT_EQ(authority.claim(requester, stranger, scope, denied),
              connects::ClaimStatus::kNotAuthorized);
    EXPECT_EQ(authority.claim(assistant, requester, scope, denied),
              connects::ClaimStatus::kNotAuthorized);

    EXPECT_TRUE(authority.is_authorized(assistant, lease.lease_id));
    EXPECT_FALSE(authority.is_authorized(stranger, lease.lease_id));
    EXPECT_EQ(authority.active_leases().size(), 1u);
}

TEST(ConnectsDelegationTest, DuplicateAndInvalidScopesAreRejected) {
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
    ASSERT_EQ(authority.claim(requester, assistant, {"scope-a", 100, 50}, lease),
              connects::ClaimStatus::kOk);

    connects::FetchLease duplicate;
    EXPECT_EQ(authority.claim(requester, assistant, {"scope-a", 100, 50},
                              duplicate),
              connects::ClaimStatus::kDuplicateScope);
    connects::FetchLease other_range;
    EXPECT_EQ(authority.claim(requester, assistant, {"scope-a", 200, 50},
                              other_range),
              connects::ClaimStatus::kOk);

    EXPECT_EQ(authority.claim(requester, assistant, {"", 0, 10}, duplicate),
              connects::ClaimStatus::kInvalidScope);
    EXPECT_EQ(authority.claim(requester, assistant, {"scope-b", 0, 0},
                              duplicate),
              connects::ClaimStatus::kInvalidScope);
    EXPECT_EQ(authority.claim(
                  requester, assistant,
                  {"scope-b", std::numeric_limits<std::uint64_t>::max(), 1},
                  duplicate),
              connects::ClaimStatus::kInvalidScope);
}

TEST(ConnectsDelegationTest, RevocationAndExpiryDenyUse) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;

    auto [clock, now] = make_clock(7000000);
    connects::DelegatedFetchAuthority authority(
        permissions, std::chrono::milliseconds(1000), now);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(requester, assistant, {"revoked-scope", 0, 16},
                              lease),
              connects::ClaimStatus::kOk);
    ASSERT_TRUE(authority.is_authorized(assistant, lease.lease_id));
    connects::FetchLease wrong_assistant_out;
    EXPECT_EQ(authority.renew(ids[2].public_key, lease.lease_id, 0,
                              wrong_assistant_out),
              connects::RenewStatus::kNotAuthorized);

    connects::PermissionRecord revoke;
    ASSERT_TRUE(permissions.revoke(requester, assistant, revoke));
    EXPECT_FALSE(authority.is_authorized(assistant, lease.lease_id));

    auto [expiry_clock, expiry_now] = make_clock(8000000);
    connects::DelegatedFetchAuthority expiring(
        permissions, std::chrono::milliseconds(1000), expiry_now);
    connects::PermissionRecord fresh_grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer,
                                  fresh_grant));
    connects::FetchLease expiring_lease;
    ASSERT_EQ(expiring.claim(requester, assistant, {"expiry-scope", 0, 8},
                             expiring_lease),
              connects::ClaimStatus::kOk);
    *expiry_clock += 1001;
    EXPECT_FALSE(expiring.is_authorized(assistant, expiring_lease.lease_id));
    EXPECT_TRUE(expiring.active_leases().empty());
}

TEST(ConnectsDelegationTest, LeaseDescriptionCarriesNoCredentials) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"opaque-scope-digest", 0, 32}, lease),
              connects::ClaimStatus::kOk);

    const std::string description = lower(describe_lease(lease));
    EXPECT_EQ(description.find("cookie"), std::string::npos);
    EXPECT_EQ(description.find("authorization"), std::string::npos);
    EXPECT_EQ(description.find("token"), std::string::npos);
    EXPECT_EQ(description.find("password"), std::string::npos);
    EXPECT_EQ(description.find("http"), std::string::npos);
}
