/**
 * @file content_authorization_test.cpp
 * @brief SDK-017 separate content actions and chunk fetch gate tests
 */

#include <falcon/content_authorization.hpp>

#include <gtest/gtest.h>

#include <limits>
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

const TenantScope kScopeA{"tenant-a", "app-1", "swarm-1"};
const TenantScope kScopeB{"tenant-b", "app-1", "swarm-1"};

SignedGrantClaim make_claim(ContentAccessAction action,
                            const std::string& device_id,
                            const std::string& tenant,
                            const std::string& nonce,
                            std::uint64_t issued = 1000,
                            std::uint64_t ttl = 600) {
    SignedGrantClaim claim;
    claim.issuer = "control-plane";
    claim.subject = device_id;
    claim.audience = content_access_audience(action);
    claim.scope = content_access_scope_name(action);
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

DeviceRecord make_device(const std::string& id, const std::string& tenant) {
    DeviceRecord record;
    record.device_id = id;
    record.tenant_id = tenant;
    record.app_id = "app-1";
    record.credential_fingerprint = kFingerprint;
    record.allowed_scopes = {"download", "discovery"};
    record.registered_at_epoch = 100;
    return record;
}

IndexedResource make_resource(const std::string& content_id,
                              const std::string& digest,
                              std::uint64_t size = 4096) {
    IndexedResource resource;
    resource.resource_id = content_id;
    resource.content_id = content_id;
    resource.digest_hex = digest;
    resource.size_bytes = size;
    resource.revision = 1;
    return resource;
}

ContentGrant make_grant(const TenantScope& scope, ContentAccessAction action,
                        std::uint64_t revision = 1) {
    ContentGrant grant;
    grant.scope = scope;
    grant.content_id = "content-1";
    grant.digest_hex = kDigest;
    grant.action = action;
    grant.granted_at_epoch = 500;
    grant.expires_at_epoch = 5000;
    grant.granted_by = "policy";
    grant.revision = revision;
    return grant;
}

ChunkFetchRequest make_request(ContentAccessAction action,
                               const TenantScope& scope = kScopeA,
                               std::uint64_t offset = 1024,
                               std::uint64_t length = 512,
                               std::uint64_t total_size = 4096,
                               std::uint64_t now = 1200) {
    ChunkFetchRequest request;
    request.scope = scope;
    request.device_id = "device-a";
    request.content_id = "content-1";
    request.digest_hex = kDigest;
    request.offset = offset;
    request.length = length;
    request.total_size = total_size;
    request.action = action;
    request.now_epoch = now;
    return request;
}

void setup(ContentAuthorizationService& service, std::string& error) {
    GrantIssuerKey key;
    key.issuer = "control-plane";
    key.public_key_hex = kPubHex;
    ASSERT_TRUE(service.add_issuer(key, error)) << error;
    ASSERT_TRUE(service.register_device(make_device("device-a", "tenant-a"),
                                        "admin", error)) << error;
    ASSERT_TRUE(service.register_device(make_device("device-b", "tenant-b"),
                                        "admin", error)) << error;
    ASSERT_TRUE(service.publish_resource(kScopeA,
                                         make_resource("content-1", kDigest),
                                         error)) << error;
    ASSERT_TRUE(service.grant_action(make_grant(kScopeA, ContentAccessAction::Discover, 1),
                                     error)) << error;
    ASSERT_TRUE(service.grant_action(make_grant(kScopeA, ContentAccessAction::Read, 2),
                                     error)) << error;
    ASSERT_TRUE(service.grant_action(make_grant(kScopeA, ContentAccessAction::Share, 3),
                                     error)) << error;
}

TEST(ContentAuthorizationTest, ReadAllowsInRangeChunkFetch) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    const auto decision = service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "r1")),
        make_request(ContentAccessAction::Read));
    EXPECT_TRUE(decision.allowed) << decision.reason_code;
    EXPECT_EQ(decision.reason_code, "ok");
    EXPECT_EQ(decision.grant_revision, 2u);
    EXPECT_EQ(decision.scope_key, encode_tenant_scope(kScopeA));
}

TEST(ContentAuthorizationTest, DiscoverReadAndShareAuthorizationsAreSeparate) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    const auto discover = sign(make_claim(ContentAccessAction::Discover,
                                          "device-a", "tenant-a", "d1"));
    const auto read = sign(make_claim(ContentAccessAction::Read,
                                      "device-a", "tenant-a", "r1"));
    const auto share = sign(make_claim(ContentAccessAction::Share,
                                       "device-a", "tenant-a", "s1"));

    EXPECT_EQ(service.authorize(discover, make_request(ContentAccessAction::Read))
                  .reason_code, "wrong_audience");
    EXPECT_EQ(service.authorize(share, make_request(ContentAccessAction::Read))
                  .reason_code, "wrong_audience");
    EXPECT_EQ(service.authorize(read, make_request(ContentAccessAction::Discover,
                                                   kScopeA, 0, 0))
                  .reason_code, "wrong_audience");

    const auto d = service.authorize(
        discover, make_request(ContentAccessAction::Discover, kScopeA, 0, 0));
    EXPECT_TRUE(d.allowed) << d.reason_code;
    const auto s = service.authorize(
        share, make_request(ContentAccessAction::Share, kScopeA, 0, 64));
    EXPECT_TRUE(s.allowed) << s.reason_code;
}

TEST(ContentAuthorizationTest, RevokingOneActionKeepsOtherActions) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    ASSERT_TRUE(service.revoke_action(kScopeA, "content-1",
                                      ContentAccessAction::Read, "admin",
                                      "quota", 1100, error)) << error;
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "r1")),
        make_request(ContentAccessAction::Read)).reason_code, "action_not_granted");
    const auto share = service.authorize(
        sign(make_claim(ContentAccessAction::Share, "device-a", "tenant-a", "s1")),
        make_request(ContentAccessAction::Share, kScopeA, 0, 64));
    EXPECT_TRUE(share.allowed) << share.reason_code;
    EXPECT_FALSE(service.grant_action(make_grant(kScopeA, ContentAccessAction::Read, 4),
                                      error));
    EXPECT_EQ(error, "action_revoked");
}

TEST(ContentAuthorizationTest, DeviceRevocationImmediatelyDeniesFetch) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    ASSERT_TRUE(service.revoke_device("device-a", "security", "lost", 1100, error))
        << error;
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "r1")),
        make_request(ContentAccessAction::Read)).reason_code, "device_revoked");
}

TEST(ContentAuthorizationTest, CrossScopeSameDigestNeverLeaksResource) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    ASSERT_TRUE(service.grant_action(make_grant(kScopeB, ContentAccessAction::Read, 1),
                                     error)) << error;
    auto req_b = make_request(ContentAccessAction::Read, kScopeB);
    req_b.device_id = "device-b";
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-b", "tenant-b", "rb1")),
        req_b).reason_code, "resource_not_found_in_scope");
}

TEST(ContentAuthorizationTest, ChunkRangesAndIndexedSizeAreValidated) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    auto signed_request = [&](const char* nonce) {
        return sign(make_claim(ContentAccessAction::Read, "device-a",
                               "tenant-a", nonce));
    };
    EXPECT_EQ(service.authorize(signed_request("range-1"),
                                make_request(ContentAccessAction::Read,
                                             kScopeA, 0, 0))
                  .reason_code, "invalid_chunk_range");
    EXPECT_EQ(service.authorize(signed_request("range-2"),
                                make_request(ContentAccessAction::Read,
                                             kScopeA, 4096, 1))
                  .reason_code, "invalid_chunk_range");
    EXPECT_EQ(service.authorize(signed_request("range-3"),
                                make_request(ContentAccessAction::Read,
                                             kScopeA, 4000, 200))
                  .reason_code, "invalid_chunk_range");
    EXPECT_EQ(service.authorize(signed_request("range-4"),
                                make_request(ContentAccessAction::Read,
                                             kScopeA, 4090,
                                             std::numeric_limits<std::uint64_t>::max(),
                                             4096))
                  .reason_code, "invalid_chunk_range");
    EXPECT_EQ(service.authorize(signed_request("range-5"),
                                make_request(ContentAccessAction::Read,
                                             kScopeA, 0, 512, 8192))
                  .reason_code, "resource_size_mismatch");
}

TEST(ContentAuthorizationTest, ExpiredAndTamperedGrantsAreRejected) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    const auto claim = make_claim(ContentAccessAction::Read, "device-a",
                                  "tenant-a", "r-exp", 1000, 100);
    const auto doc = sign(claim);
    EXPECT_EQ(service.authorize(doc, make_request(ContentAccessAction::Read,
                                                  kScopeA, 1024, 512, 4096, 1100))
                  .reason_code, "grant_expired");
    auto tampered = doc;
    tampered.signature_hex.back() = (tampered.signature_hex.back() == 'a') ? 'b' : 'a';
    EXPECT_EQ(service.authorize(tampered, make_request(ContentAccessAction::Read))
                  .reason_code, "signature_verification_failed");

    const auto fresh = sign(make_claim(ContentAccessAction::Read, "device-a",
                                       "tenant-a", "r-fresh", 5000, 600));
    EXPECT_EQ(service.authorize(fresh, make_request(ContentAccessAction::Read,
                                                    kScopeA, 1024, 512, 4096, 5500))
                  .reason_code, "action_grant_expired");
}

TEST(ContentAuthorizationTest, ReplayAndClaimBindingAreEnforced) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    const auto doc = sign(make_claim(ContentAccessAction::Read, "device-a",
                                     "tenant-a", "r-replay"));
    EXPECT_TRUE(service.authorize(doc, make_request(ContentAccessAction::Read))
                    .allowed);
    EXPECT_EQ(service.authorize(doc, make_request(ContentAccessAction::Read))
                  .reason_code, "replayed_grant");

    auto wrong_scope = make_claim(ContentAccessAction::Read, "device-a",
                                  "tenant-a", "r-scope");
    wrong_scope.scope = "download";
    EXPECT_EQ(service.authorize(sign(wrong_scope),
                                make_request(ContentAccessAction::Read))
                  .reason_code, "action_scope_mismatch");
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-b", "tenant-a", "r-dev")),
        make_request(ContentAccessAction::Read)).reason_code, "device_mismatch");
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-b", "r-ten")),
        make_request(ContentAccessAction::Read)).reason_code, "tenant_mismatch");
}

TEST(ContentAuthorizationTest, DigestAndRequestIdentityAreValidated) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    auto req = make_request(ContentAccessAction::Read);
    req.digest_hex =
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "d-1")),
        req).reason_code, "digest_mismatch");
    req = make_request(ContentAccessAction::Read);
    req.content_id = "other-content";
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "d-2")),
        req).reason_code, "action_not_granted");
    req = make_request(ContentAccessAction::Read, TenantScope{"", "app-1", "swarm-1"});
    EXPECT_EQ(service.authorize(
        sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "d-3")),
        req).reason_code, "invalid_tenant_scope");
}

TEST(ContentAuthorizationTest, UnknownActionAndValidationErrorBranches) {
    EXPECT_STREQ(content_access_action_name(static_cast<ContentAccessAction>(99)),
                 "unknown");
    EXPECT_STREQ(content_access_audience(static_cast<ContentAccessAction>(99)),
                 "content:unknown");

    ContentAuthorizationService service;
    std::string error;
    setup(service, error);
    auto invalid = make_grant(kScopeA, ContentAccessAction::Read);
    invalid.content_id.clear();
    EXPECT_FALSE(service.grant_action(invalid, error));
    EXPECT_EQ(error, "invalid_content_grant");
    auto extra = make_grant(kScopeA, ContentAccessAction::Read, 2);
    extra.content_id = "content-extra";
    ASSERT_TRUE(service.grant_action(extra, error)) << error;
    EXPECT_FALSE(service.grant_action(extra, error));
    EXPECT_EQ(error, "duplicate_content_grant");

    EXPECT_FALSE(service.revoke_action({}, "content-1", ContentAccessAction::Read,
                                       "admin", "reason", 1100, error));
    EXPECT_EQ(error, "invalid_tenant_scope");
    EXPECT_FALSE(service.revoke_action(kScopeA, "content-1", ContentAccessAction::Read,
                                       "", "reason", 1100, error));
    EXPECT_EQ(error, "missing_actor");
    EXPECT_FALSE(service.revoke_action(kScopeA, "missing-content",
                                       ContentAccessAction::Read, "admin",
                                       "reason", 1100, error));
    EXPECT_EQ(error, "unknown_grant");
    EXPECT_EQ(service.active_grant_count(), 4u);
}

TEST(ContentAuthorizationTest, UnknownDeviceEarlyGrantAndDiscoveryRangeDenials) {
    ContentAuthorizationService service;
    std::string error;
    setup(service, error);

    auto request = make_request(ContentAccessAction::Read);
    request.device_id.clear();
    EXPECT_EQ(service.authorize(
                  sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a", "r1")),
                  request).reason_code,
              "invalid_request");

    request = make_request(ContentAccessAction::Read);
    request.device_id = "device-unknown";
    EXPECT_EQ(service.authorize(
                  sign(make_claim(ContentAccessAction::Read, "device-unknown",
                                  "tenant-a", "r2")),
                  request).reason_code,
              "unknown_device");

    request = make_request(ContentAccessAction::Read, kScopeA, 1024, 512, 4096, 400);
    EXPECT_EQ(service.authorize(
                  sign(make_claim(ContentAccessAction::Read, "device-a", "tenant-a",
                                  "r3", 300, 600)),
                  request).reason_code,
              "action_grant_not_yet_valid");

    request = make_request(ContentAccessAction::Discover, kScopeA, 0, 0, 4096, 1200);
    request.offset = 1;
    EXPECT_EQ(service.authorize(
                  sign(make_claim(ContentAccessAction::Discover, "device-a",
                                  "tenant-a", "d1")),
                  request).reason_code,
              "invalid_discovery_request");
}

} // namespace
} // namespace falcon
