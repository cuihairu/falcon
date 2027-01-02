/**
 * @file revocation_degradation_test.cpp
 * @brief SDK-018 revocation, degradation and standalone download tests
 */

#include <falcon/revocation_degradation.hpp>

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
constexpr const char* kDigest =
    "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

const TenantScope kScope{"tenant-a", "app-1", "swarm-1"};

SignedGrantDocument sign_read(const std::string& nonce,
                              std::uint64_t issued = 1000) {
    SignedGrantClaim claim;
    claim.issuer = "control-plane";
    claim.subject = "device-a";
    claim.audience = "content:read";
    claim.scope = "read";
    claim.organization_id = "tenant-a";
    claim.nonce = nonce;
    claim.issued_at_epoch = issued;
    claim.expires_at_epoch = issued + 600;
    SignedGrantDocument doc;
    doc.payload = encode_signed_grant_payload(claim);
    doc.signature_hex = sign_signed_grant_payload(doc.payload, kSeedHex);
    return doc;
}

void setup(ContentAuthorizationService& auth,
           RevocationDegradationController& controller,
           std::string& error) {
    GrantIssuerKey key;
    key.issuer = "control-plane";
    key.public_key_hex = kPubHex;
    ASSERT_TRUE(auth.add_issuer(key, error)) << error;
    DeviceRecord device;
    device.device_id = "device-a";
    device.tenant_id = "tenant-a";
    device.app_id = "app-1";
    device.credential_fingerprint = kFingerprint;
    device.allowed_scopes = {"download"};
    device.registered_at_epoch = 100;
    ASSERT_TRUE(auth.register_device(device, "admin", error)) << error;
    IndexedResource resource;
    resource.resource_id = "content-1";
    resource.content_id = "content-1";
    resource.digest_hex = kDigest;
    resource.size_bytes = 4096;
    resource.revision = 1;
    ASSERT_TRUE(auth.publish_resource(kScope, resource, error)) << error;
    ContentGrant grant;
    grant.scope = kScope;
    grant.content_id = "content-1";
    grant.digest_hex = kDigest;
    grant.action = ContentAccessAction::Read;
    grant.granted_at_epoch = 500;
    grant.expires_at_epoch = 5000;
    grant.granted_by = "policy";
    grant.revision = 1;
    ASSERT_TRUE(auth.grant_action(grant, error)) << error;
    controller.set_managed_origin_hosts({"cdn.example", "origin.example"});
    controller.set_standalone_allowed_hosts({"self.example"});
}

FetchIntent make_managed(const char* nonce,
                         const std::string& host = "origin.example",
                         std::uint64_t now = 1200) {
    FetchIntent intent;
    intent.managed = true;
    intent.origin_host = host;
    intent.now_epoch = now;
    intent.chunk.scope = kScope;
    intent.chunk.device_id = "device-a";
    intent.chunk.content_id = "content-1";
    intent.chunk.digest_hex = kDigest;
    intent.chunk.offset = 0;
    intent.chunk.length = 4096;
    intent.chunk.total_size = 4096;
    intent.chunk.action = ContentAccessAction::Read;
    intent.chunk.now_epoch = now;
    intent.grant = sign_read(nonce);
    return intent;
}

FetchIntent make_standalone(const std::string& host = "self.example") {
    FetchIntent intent;
    intent.managed = false;
    intent.self_owned_source = true;
    intent.origin_host = host;
    intent.now_epoch = 1200;
    return intent;
}

TEST(RevocationDegradationTest, AuthorizedManagedFetchAllowsOriginFallback) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    const auto decision = controller.submit(make_managed("ok-1"));
    EXPECT_TRUE(decision.allowed) << decision.reason_code;
    EXPECT_EQ(decision.channel, FetchChannel::Managed);
    EXPECT_TRUE(decision.allow_origin_fallback);
    EXPECT_STREQ(fetch_channel_name(decision.channel), "managed");
}

TEST(RevocationDegradationTest, ActionRevocationDeniesManagedFetchAndOriginFallback) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    ASSERT_TRUE(controller.revoke_action(kScope, "content-1",
                                         ContentAccessAction::Read, "admin",
                                         "revoked", 1100, error)) << error;
    const auto decision = controller.submit(make_managed("rev-1"));
    EXPECT_FALSE(decision.allowed);
    EXPECT_EQ(decision.channel, FetchChannel::Denied);
    EXPECT_FALSE(decision.allow_origin_fallback);
    EXPECT_EQ(decision.reason_code, "authorization_revoked");
    EXPECT_EQ(controller.revocation_count(), 1u);
}

TEST(RevocationDegradationTest, DeviceAndTenantRevocationDenyManagedFetch) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    ASSERT_TRUE(controller.revoke_tenant("tenant-a", "admin", "offboarded", 1100,
                                         error)) << error;
    EXPECT_EQ(controller.submit(make_managed("ten-1")).reason_code,
              "authorization_revoked");

    ContentAuthorizationService auth2;
    RevocationDegradationController controller2(auth2);
    setup(auth2, controller2, error);
    ASSERT_TRUE(controller2.revoke_device("device-a", "security", "lost", 1100,
                                          error)) << error;
    EXPECT_EQ(controller2.submit(make_managed("dev-1")).reason_code,
              "authorization_revoked");
}

TEST(RevocationDegradationTest, RevocationWinsOverFreshSignedGrant) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    ASSERT_TRUE(controller.revoke_action(kScope, "content-1",
                                         ContentAccessAction::Read, "admin",
                                         "revoked", 1100, error)) << error;
    auto intent = make_managed("fresh-after-revoke", "origin.example", 1200);
    intent.grant = sign_read("fresh-after-revoke", 1150);
    const auto decision = controller.submit(intent);
    EXPECT_FALSE(decision.allowed);
    EXPECT_FALSE(decision.allow_origin_fallback);
    EXPECT_EQ(decision.reason_code, "authorization_revoked");
}

TEST(RevocationDegradationTest, InterruptionPausesManagedWithoutOriginFallback) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    controller.on_interruption(1300);
    EXPECT_FALSE(controller.managed_available());
    EXPECT_EQ(controller.last_interruption_epoch(), 1300u);
    const auto managed = controller.submit(make_managed("int-1", "origin.example", 1400));
    EXPECT_FALSE(managed.allowed);
    EXPECT_FALSE(managed.allow_origin_fallback);
    EXPECT_EQ(managed.reason_code, "managed_network_unavailable");

    const auto standalone = controller.submit(make_standalone());
    EXPECT_TRUE(standalone.allowed) << standalone.reason_code;
    EXPECT_EQ(standalone.channel, FetchChannel::Standalone);

    controller.on_restoration(1500);
    EXPECT_TRUE(controller.managed_available());
    EXPECT_TRUE(controller.submit(make_managed("int-2")).allowed);
}

TEST(RevocationDegradationTest, DeniedAuthorizationNeverFallsBackToOrigin) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    auto bad_claim = make_managed("bad-2").grant;
    SignedGrantClaim claim;
    ASSERT_TRUE(decode_signed_grant_payload(bad_claim.payload, claim));
    claim.scope = "discover";
    SignedGrantDocument wrong_scope;
    wrong_scope.payload = encode_signed_grant_payload(claim);
    wrong_scope.signature_hex = sign_signed_grant_payload(wrong_scope.payload,
                                                          kSeedHex);
    auto intent = make_managed("bad-3", "origin.example", 1200);
    intent.grant = wrong_scope;
    const auto decision = controller.submit(intent);
    EXPECT_FALSE(decision.allowed);
    EXPECT_FALSE(decision.allow_origin_fallback);
    EXPECT_EQ(decision.reason_code, "action_scope_mismatch");
    auto invalid = make_managed("bad-4", "origin.example", 1200);
    invalid.grant.signature_hex = "deadbeef";
    const auto bad_sig = controller.submit(invalid);
    EXPECT_FALSE(bad_sig.allowed);
    EXPECT_FALSE(bad_sig.allow_origin_fallback);
    EXPECT_EQ(bad_sig.reason_code, "signature_verification_failed");
}

TEST(RevocationDegradationTest, UnauthorizedOriginHostIsRejected) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    const auto decision = controller.submit(
        make_managed("host-1", "official.example", 1200));
    EXPECT_FALSE(decision.allowed);
    EXPECT_FALSE(decision.allow_origin_fallback);
    EXPECT_EQ(decision.reason_code, "origin_host_not_authorized");
}

TEST(RevocationDegradationTest, StandaloneRequiresSelfOwnedAllowedHost) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    EXPECT_EQ(controller.submit(make_standalone("official.example")).reason_code,
              "standalone_host_not_allowed");
    auto non_owned = make_standalone("self.example");
    non_owned.self_owned_source = false;
    EXPECT_EQ(controller.submit(non_owned).reason_code,
              "standalone_requires_self_owned_source");
}

TEST(RevocationDegradationTest, StandaloneSurvivesAllManagedRevocations) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);
    ASSERT_TRUE(controller.revoke_tenant("tenant-a", "admin", "offboarded", 1000,
                                         error)) << error;
    ASSERT_TRUE(controller.revoke_device("device-a", "security", "lost", 1050,
                                         error)) << error;
    controller.on_interruption(1100);
    const auto standalone = controller.submit(make_standalone());
    EXPECT_TRUE(standalone.allowed) << standalone.reason_code;
    EXPECT_EQ(standalone.channel, FetchChannel::Standalone);
    EXPECT_TRUE(standalone.allow_origin_fallback);
    EXPECT_TRUE(standalone.standalone_preserved);
}

TEST(RevocationDegradationTest, ChannelNamesAndInvalidTenantRevocation) {
    EXPECT_STREQ(fetch_channel_name(FetchChannel::Managed), "managed");
    EXPECT_STREQ(fetch_channel_name(FetchChannel::Standalone), "standalone");
    EXPECT_STREQ(fetch_channel_name(FetchChannel::Denied), "denied");
    EXPECT_STREQ(fetch_channel_name(static_cast<FetchChannel>(99)), "unknown");

    ContentAuthorizationService authorization;
    RevocationDegradationController controller(authorization);
    std::string error;
    EXPECT_FALSE(controller.revoke_tenant("", "admin", "reason", 100, error));
    EXPECT_EQ(error, "invalid_revocation");
    EXPECT_FALSE(controller.revoke_tenant("tenant-a", "", "reason", 100, error));
    EXPECT_EQ(error, "invalid_revocation");
}

TEST(RevocationDegradationTest, NonMatchingRevocationKindsFallThrough) {
    ContentAuthorizationService auth;
    RevocationDegradationController controller(auth);
    std::string error;
    setup(auth, controller, error);

    ContentGrant other_grant;
    other_grant.scope = kScope;
    other_grant.content_id = "other-content";
    other_grant.digest_hex = kDigest;
    other_grant.action = ContentAccessAction::Read;
    other_grant.granted_at_epoch = 500;
    other_grant.expires_at_epoch = 5000;
    other_grant.granted_by = "policy";
    other_grant.revision = 1;
    ASSERT_TRUE(auth.grant_action(other_grant, error)) << error;
    ASSERT_TRUE(controller.revoke_action(kScope, "other-content",
                                         ContentAccessAction::Read,
                                         "admin", "other", 1100, error)) << error;
    DeviceRecord other_device;
    other_device.device_id = "other-device";
    other_device.tenant_id = "tenant-a";
    other_device.app_id = "app-1";
    other_device.credential_fingerprint = kFingerprint;
    other_device.allowed_scopes = {"download"};
    other_device.registered_at_epoch = 100;
    ASSERT_TRUE(auth.register_device(other_device, "admin", error)) << error;
    ASSERT_TRUE(controller.revoke_device("other-device", "security", "lost",
                                         1100, error)) << error;
    ASSERT_TRUE(controller.revoke_tenant("other-tenant", "admin", "offboarded",
                                         1100, error)) << error;

    auto intent = make_managed("non-matching-revocations");
    intent.grant = sign_read("non-matching-revocations", 1150);
    const auto decision = controller.submit(intent);
    EXPECT_TRUE(decision.allowed) << decision.reason_code;
}

} // namespace
} // namespace falcon
