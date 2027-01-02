/**
 * @file device_authorization_test.cpp
 * @brief SDK-016 device registration, short-lived access, renewal and revocation
 */

#include <falcon/device_authorization.hpp>

#include <gtest/gtest.h>

#include <string>

namespace falcon {
namespace {

constexpr const char* kSeedHex =
    "9d61b19deffd5a60ba844af492ec2cc44449c5697b326919703bac031cae7f60";
constexpr const char* kPubHex =
    "d75a980182b10ab7d54bfed3c964073a0ee172f3daa62325af021a68f707511a";
constexpr const char* kFingerprint =
    "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

DeviceRecord make_device(const std::string& id = "device-1",
                         const std::string& tenant = "tenant-a") {
    DeviceRecord record;
    record.device_id = id;
    record.tenant_id = tenant;
    record.app_id = "app-1";
    record.credential_fingerprint = kFingerprint;
    record.allowed_scopes = {"download", "discovery"};
    record.registered_at_epoch = 100;
    return record;
}

SignedGrantClaim make_claim(const std::string& device_id,
                            const std::string& tenant,
                            const std::string& scope,
                            const std::string& nonce,
                            std::uint64_t issued = 1000,
                            std::uint64_t ttl = 600) {
    SignedGrantClaim claim;
    claim.issuer = "control-plane";
    claim.subject = device_id;
    claim.audience = "device-access";
    claim.scope = scope;
    claim.organization_id = tenant;
    claim.nonce = nonce;
    claim.issued_at_epoch = issued;
    claim.expires_at_epoch = issued + ttl;
    return claim;
}

SignedGrantDocument sign(const SignedGrantClaim& claim) {
    SignedGrantDocument doc;
    doc.payload = encode_signed_grant_payload(claim);
    doc.signature_hex = sign_signed_grant_payload(doc.payload, kSeedHex);
    return doc;
}

DeviceAuthorization make_auth(std::string& error) {
    DeviceAuthorization auth;
    GrantIssuerKey key;
    key.issuer = "control-plane";
    key.public_key_hex = kPubHex;
    EXPECT_TRUE(auth.add_issuer(key, error)) << error;
    return auth;
}

TEST(DeviceAuthorizationTest, RegisterAndAuthorizeWithShortLivedGrant) {
    std::string error;
    auto auth = make_auth(error);
    ASSERT_TRUE(auth.register_device(make_device(), "admin@tenant-a", error)) << error;
    DeviceAccessGrant out;
    const auto doc = sign(make_claim("device-1", "tenant-a", "download", "n1"));
    ASSERT_TRUE(auth.authorize(doc, 1200, out, error)) << error;
    EXPECT_EQ(out.device_id, "device-1");
    EXPECT_EQ(out.tenant_id, "tenant-a");
    EXPECT_EQ(out.app_id, "app-1");
    EXPECT_EQ(out.scope, "download");
    EXPECT_EQ(out.issued_at_epoch, 1000u);
    EXPECT_EQ(out.expires_at_epoch, 1600u);
    EXPECT_EQ(auth.authorization_count(), 1u);
    const auto events = auth.events("device-1");
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].kind, DeviceAccessEventKind::Registered);
    EXPECT_EQ(events[1].kind, DeviceAccessEventKind::Authorized);
    EXPECT_STREQ(device_access_event_kind_name(events[1].kind), "authorized");
}

TEST(DeviceAuthorizationTest, RenewalAdvancesAccessAndOldGrantIsReplayed) {
    std::string error;
    auto auth = make_auth(error);
    ASSERT_TRUE(auth.register_device(make_device(), "admin", error)) << error;
    const auto first = sign(make_claim("device-1", "tenant-a", "download", "n1",
                                       1000, 900));
    const auto second = sign(make_claim("device-1", "tenant-a", "discovery", "n2",
                                        1500, 900));
    DeviceAccessGrant out;
    ASSERT_TRUE(auth.authorize(first, 1200, out, error)) << error;
    ASSERT_TRUE(auth.authorize(second, 1600, out, error)) << error;
    EXPECT_EQ(out.scope, "discovery");
    EXPECT_EQ(out.issued_at_epoch, 1500u);
    EXPECT_EQ(auth.authorization_count(), 1u);
    EXPECT_FALSE(auth.authorize(first, 1700, out, error));
    EXPECT_EQ(error, "replayed_grant");
    const auto events = auth.events("device-1");
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(events[2].kind, DeviceAccessEventKind::Renewed);
}

TEST(DeviceAuthorizationTest, StaleRenewalIsRejected) {
    std::string error;
    auto auth = make_auth(error);
    ASSERT_TRUE(auth.register_device(make_device(), "admin", error)) << error;
    const auto newer = sign(make_claim("device-1", "tenant-a", "download", "n2",
                                       1500, 900));
    const auto older = sign(make_claim("device-1", "tenant-a", "download", "n1",
                                       1000, 900));
    DeviceAccessGrant out;
    ASSERT_TRUE(auth.authorize(newer, 1600, out, error)) << error;
    EXPECT_FALSE(auth.authorize(older, 1700, out, error));
    EXPECT_EQ(error, "stale_renewal");
}

TEST(DeviceAuthorizationTest, RevocationImmediatelyInvalidatesAndBlocksRenewal) {
    std::string error;
    auto auth = make_auth(error);
    ASSERT_TRUE(auth.register_device(make_device(), "admin", error)) << error;
    const auto first = sign(make_claim("device-1", "tenant-a", "download", "n1",
                                       1000, 600));
    const auto renewal = sign(make_claim("device-1", "tenant-a", "download", "n2",
                                         1500, 600));
    DeviceAccessGrant out;
    ASSERT_TRUE(auth.authorize(first, 1200, out, error)) << error;
    ASSERT_TRUE(auth.revoke_device("device-1", "security", "lost", 1400, error))
        << error;
    EXPECT_EQ(auth.authorization_count(), 0u);
    EXPECT_FALSE(auth.authorize(renewal, 1500, out, error));
    EXPECT_EQ(error, "device_revoked");
    DeviceRecord record;
    ASSERT_TRUE(auth.get("device-1", record));
    EXPECT_EQ(record.status, DeviceStatus::Revoked);
    EXPECT_EQ(record.revoked_at_epoch, 1400u);
    EXPECT_EQ(record.revoke_reason, "lost");
    EXPECT_FALSE(auth.revoke_device("device-1", "security", "again", 1500, error));
    EXPECT_EQ(error, "already_revoked");
    const auto events = auth.events("device-1");
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(events[2].kind, DeviceAccessEventKind::Revoked);
    EXPECT_EQ(events[2].reason, "lost");
}

TEST(DeviceAuthorizationTest, WrongDeviceTenantScopeAndAudienceAreRejected) {
    std::string error;
    auto auth = make_auth(error);
    ASSERT_TRUE(auth.register_device(make_device("device-1", "tenant-a"), "admin",
                                     error)) << error;
    ASSERT_TRUE(auth.register_device(make_device("device-2", "tenant-b"), "admin",
                                     error)) << error;
    DeviceAccessGrant out;
    EXPECT_FALSE(auth.authorize(
        sign(make_claim("device-9", "tenant-a", "download", "n1")), 1200, out, error));
    EXPECT_EQ(error, "unknown_device");
    EXPECT_FALSE(auth.authorize(
        sign(make_claim("device-1", "tenant-b", "download", "n2")), 1200, out, error));
    EXPECT_EQ(error, "tenant_mismatch");
    EXPECT_FALSE(auth.authorize(
        sign(make_claim("device-1", "tenant-a", "upload", "n3")), 1200, out, error));
    EXPECT_EQ(error, "scope_not_allowed");

    auto bad_audience = make_claim("device-1", "tenant-a", "download", "n4");
    bad_audience.audience = "wrong-service";
    EXPECT_FALSE(auth.authorize(sign(bad_audience), 1200, out, error));
    EXPECT_EQ(error, "wrong_audience");

    // Revoking one device leaves the other device usable in its own tenant.
    ASSERT_TRUE(auth.revoke_device("device-1", "admin", "compromised", 1300, error))
        << error;
    ASSERT_TRUE(auth.authorize(
        sign(make_claim("device-2", "tenant-b", "download", "n5")), 1400, out, error))
        << error;
}

TEST(DeviceAuthorizationTest, LongLivedAndPreRegistrationGrantsAreRejected) {
    std::string error;
    auto auth = make_auth(error);
    ASSERT_TRUE(auth.register_device(make_device(), "admin", error)) << error;
    DeviceAccessGrant out;
    EXPECT_FALSE(auth.authorize(
        sign(make_claim("device-1", "tenant-a", "download", "n1", 1000,
                        kMaxDeviceAccessTtlSeconds + 1)),
        1200, out, error));
    EXPECT_EQ(error, "grant_ttl_too_long");
    EXPECT_FALSE(auth.authorize(
        sign(make_claim("device-1", "tenant-a", "download", "n2", 50, 2000)),
        1200, out, error));
    EXPECT_EQ(error, "grant_before_registration");
}

TEST(DeviceAuthorizationTest, InvalidRegistrationNeverCreatesDevice) {
    std::string error;
    auto auth = make_auth(error);
    auto record = make_device();
    record.credential_fingerprint = "not-hex";
    EXPECT_FALSE(auth.register_device(record, "admin", error));
    EXPECT_EQ(error, "invalid_device_record");
    record = make_device();
    record.allowed_scopes = {"download", ""};
    EXPECT_FALSE(auth.register_device(record, "admin", error));
    EXPECT_EQ(error, "invalid_device_scope");
    record = make_device();
    EXPECT_FALSE(auth.register_device(record, "", error));
    EXPECT_EQ(error, "missing_actor");
    ASSERT_TRUE(auth.register_device(record, "admin", error)) << error;
    EXPECT_FALSE(auth.register_device(record, "admin", error));
    EXPECT_EQ(error, "duplicate_device_id");
    EXPECT_EQ(auth.events().size(), 1u);
}

TEST(DeviceAuthorizationTest, UnknownDeviceAndMissingActorRevokeFailures) {
    DeviceAuthorization auth;
    std::string error;
    EXPECT_FALSE(auth.revoke_device("missing", "admin", "reason", 100, error));
    EXPECT_EQ(error, "unknown_device");

    ASSERT_TRUE(auth.register_device(make_device("dev-x"), "admin", error)) << error;
    EXPECT_FALSE(auth.revoke_device("dev-x", "", "reason", 100, error));
    EXPECT_EQ(error, "missing_actor");

    EXPECT_STREQ(device_access_event_kind_name(
                     static_cast<DeviceAccessEventKind>(99)), "unknown");
    EXPECT_STREQ(device_access_event_kind_name(DeviceAccessEventKind::Registered),
                 "registered");
    EXPECT_STREQ(device_access_event_kind_name(DeviceAccessEventKind::Authorized),
                 "authorized");
    EXPECT_STREQ(device_access_event_kind_name(DeviceAccessEventKind::Renewed),
                 "renewed");
    EXPECT_STREQ(device_access_event_kind_name(DeviceAccessEventKind::Revoked),
                 "revoked");
}

} // namespace
} // namespace falcon
