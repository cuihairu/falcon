/**
 * @file trust_profile_test.cpp
 * @brief SDK-019 hosted/self-hosted trust profile isolation tests
 */

#include <falcon/trust_profile.hpp>

#include <falcon/instance_config.hpp>

#include <gtest/gtest.h>

#include <string>

namespace falcon {
namespace {

TrustProfile make_hosted() {
    TrustProfile profile;
    profile.mode = DeploymentMode::Hosted;
    profile.profile_id = "hosted-default";
    profile.allowed_endpoints = {"api.falcon.example", "cdn.falcon.example",
                                 "enterprise.tenant.example"};
    profile.trusted_issuers = {"falcon-hosted-ca", "tenant-admin"};
    profile.trusted_catalog_roots = {"falcon-hosted-catalog-root"};
    profile.updated_at_epoch = 1000;
    return profile;
}

TrustProfile make_self_hosted() {
    TrustProfile profile;
    profile.mode = DeploymentMode::SelfHosted;
    profile.profile_id = "self-owned";
    profile.allowed_endpoints = {"mirror.corp.internal", "127.0.0.1"};
    profile.trusted_issuers = {"corp-ca", "corp-device-issuer"};
    profile.trusted_catalog_roots = {"corp-catalog-root"};
    profile.updated_at_epoch = 1000;
    return profile;
}

TEST(TrustProfileTest, HostedAndSelfHostedProfilesCoexistSeparately) {
    TrustProfileRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_profile(make_hosted(), error)) << error;
    ASSERT_TRUE(registry.register_profile(make_self_hosted(), error)) << error;
    EXPECT_EQ(registry.profile_count(), 2u);
    TrustProfile out;
    ASSERT_TRUE(registry.select(DeploymentMode::Hosted, "hosted-default", out, error));
    EXPECT_EQ(out.mode, DeploymentMode::Hosted);
    ASSERT_TRUE(registry.select(DeploymentMode::SelfHosted, "self-owned", out, error));
    EXPECT_EQ(out.mode, DeploymentMode::SelfHosted);
    EXPECT_STREQ(deployment_mode_name(out.mode), "self-hosted");
    EXPECT_FALSE(registry.select(DeploymentMode::SelfHosted, "hosted-default",
                                 out, error));
    EXPECT_EQ(error, "profile_mode_mismatch");
    EXPECT_FALSE(registry.select(DeploymentMode::Hosted, "unknown", out, error));
    EXPECT_EQ(error, "unknown_profile");
}

TEST(TrustProfileTest, SelfHostedNeverAllowsOfficialEndpointsOrSubdomains) {
    TrustProfileRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_profile(make_self_hosted(), error)) << error;
    EXPECT_TRUE(registry.authorize_endpoint(DeploymentMode::SelfHosted,
                                            "self-owned", "mirror.corp.internal",
                                            error)) << error;
    EXPECT_TRUE(registry.authorize_endpoint(DeploymentMode::SelfHosted,
                                            "self-owned", "MIRROR.CORP.INTERNAL.",
                                            error)) << error;
    for (const std::string& official : {
             "api.falcon.example", "cdn.falcon.example",
             "update.falcon.example", "eu.api.falcon.example",
             "API.FALCON.EXAMPLE."}) {
        EXPECT_FALSE(registry.authorize_endpoint(DeploymentMode::SelfHosted,
                                                 "self-owned", official, error));
        EXPECT_EQ(error, "official_endpoint_blocked");
        EXPECT_TRUE(is_sdk_official_endpoint(official));
    }
    EXPECT_FALSE(registry.authorize_endpoint(DeploymentMode::SelfHosted,
                                             "self-owned", "external.example",
                                             error));
    EXPECT_EQ(error, "endpoint_not_allowed");
}

TEST(TrustProfileTest, SelfHostedRejectsHostedTrustAnchors) {
    TrustProfileRegistry registry;
    std::string error;
    auto endpoint_profile = make_self_hosted();
    endpoint_profile.allowed_endpoints.push_back("api.falcon.example");
    EXPECT_FALSE(registry.register_profile(endpoint_profile, error));
    EXPECT_EQ(error, "official_endpoint_in_self_hosted");

    auto issuer_profile = make_self_hosted();
    issuer_profile.trusted_issuers.push_back("falcon-hosted-ca");
    EXPECT_FALSE(registry.register_profile(issuer_profile, error));
    EXPECT_EQ(error, "hosted_anchor_in_self_hosted");

    auto catalog_profile = make_self_hosted();
    catalog_profile.trusted_catalog_roots.push_back("falcon-hosted-catalog-root");
    EXPECT_FALSE(registry.register_profile(catalog_profile, error));
    EXPECT_EQ(error, "hosted_anchor_in_self_hosted");

    ASSERT_TRUE(registry.register_profile(make_hosted(), error)) << error;
    ASSERT_TRUE(registry.register_profile(make_self_hosted(), error)) << error;
    EXPECT_FALSE(registry.authorize_issuer(DeploymentMode::SelfHosted,
                                           "self-owned", "falcon-hosted-ca",
                                           error));
    EXPECT_EQ(error, "hosted_anchor_in_self_hosted");
    EXPECT_FALSE(registry.authorize_issuer(DeploymentMode::SelfHosted,
                                           "self-owned", "unknown-ca", error));
    EXPECT_EQ(error, "issuer_not_trusted");
    EXPECT_TRUE(registry.authorize_issuer(DeploymentMode::SelfHosted,
                                          "self-owned", "corp-ca", error)) << error;
}

TEST(TrustProfileTest, HostedRequiresHostedAnchorsAndRejectsDuplicates) {
    TrustProfileRegistry registry;
    std::string error;
    auto no_anchor = make_hosted();
    no_anchor.trusted_issuers = {"tenant-admin"};
    EXPECT_FALSE(registry.register_profile(no_anchor, error));
    EXPECT_EQ(error, "hosted_profile_requires_hosted_anchor");
    ASSERT_TRUE(registry.register_profile(make_hosted(), error)) << error;
    auto duplicate = make_self_hosted();
    duplicate.profile_id = "hosted-default";
    EXPECT_FALSE(registry.register_profile(duplicate, error));
    EXPECT_EQ(error, "duplicate_profile_id");
    EXPECT_TRUE(registry.authorize_issuer(DeploymentMode::Hosted,
                                          "hosted-default", "falcon-hosted-ca",
                                          error)) << error;
}

TEST(TrustProfileTest, InvalidProfileFieldsAreRejected) {
    TrustProfileRegistry registry;
    std::string error;
    auto profile = make_self_hosted();
    profile.profile_id = "";
    EXPECT_FALSE(registry.register_profile(profile, error));
    EXPECT_EQ(error, "invalid_trust_profile");
    profile = make_self_hosted();
    profile.updated_at_epoch = 0;
    EXPECT_FALSE(registry.register_profile(profile, error));
    EXPECT_EQ(error, "invalid_trust_profile");
    profile = make_self_hosted();
    profile.allowed_endpoints = {""};
    EXPECT_FALSE(registry.register_profile(profile, error));
    EXPECT_EQ(error, "invalid_profile_endpoint");
    profile = make_self_hosted();
    profile.trusted_issuers = {""};
    EXPECT_FALSE(registry.register_profile(profile, error));
    EXPECT_EQ(error, "invalid_profile_issuer");
    profile = make_self_hosted();
    profile.trusted_catalog_roots = {""};
    EXPECT_FALSE(registry.register_profile(profile, error));
    EXPECT_EQ(error, "invalid_profile_catalog_root");
    EXPECT_EQ(registry.profile_count(), 0u);
}

TEST(TrustProfileTest, SelfHostedNetworkPolicyBlocksOfficialUrlsAtAdmission) {
    const auto policy = make_self_hosted_network_policy(make_self_hosted());
    EXPECT_TRUE(policy.block_official_network);
    EXPECT_EQ(policy.allowed_hosts.size(), 2u);
    CapabilityPolicy capabilities(InstanceConfigCapabilities{}, {}, false,
                                  policy);
    EXPECT_EQ(capabilities.authorize_task_url(
                  "https://api.falcon.example/update.json", "https")
                  .reason_code,
              "official_network_blocked");
    EXPECT_EQ(capabilities.authorize_task_url(
                  "https://cdn.falcon.example/asset.bin", "https")
                  .reason_code,
              "official_network_blocked");
    EXPECT_EQ(capabilities.authorize_task_url(
                  "https://tenant.api.falcon.example/asset.bin", "https")
                  .reason_code,
              "official_network_blocked");
    EXPECT_EQ(capabilities.authorize_task_url(
                  "https://unlisted.example/asset.bin", "https")
                  .reason_code,
              "official_network_blocked");
    EXPECT_EQ(capabilities.authorize_task_url(
                  "https://mirror.corp.internal/asset.bin", "https")
                  .reason_code,
              "allowed");
}

TEST(TrustProfileTest, DerivedPolicyFiltersOfficialHostsEvenFromMixedProfile) {
    TrustProfile mixed = make_self_hosted();
    mixed.allowed_endpoints.push_back("cdn.falcon.example");
    const auto policy = make_self_hosted_network_policy(mixed);
    EXPECT_TRUE(policy.block_official_network);
    EXPECT_EQ(policy.allowed_hosts.count("cdn.falcon.example"), 0u);
    EXPECT_EQ(policy.allowed_hosts.count("mirror.corp.internal"), 1u);
}

TEST(TrustProfileTest, DeploymentModeNamesIncludeUnknownFallback) {
    EXPECT_STREQ(deployment_mode_name(DeploymentMode::Hosted), "hosted");
    EXPECT_STREQ(deployment_mode_name(DeploymentMode::SelfHosted), "self-hosted");
    EXPECT_STREQ(deployment_mode_name(static_cast<DeploymentMode>(99)), "unknown");
}

} // namespace
} // namespace falcon
