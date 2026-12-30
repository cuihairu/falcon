// SDK-008: independent role switches for discovery / download / announce /
// upload, and download-only configuration must not require a listener.

#include <falcon/session_roles.hpp>

#include <gtest/gtest.h>

#include <string>

namespace falcon {
namespace {

TEST(SessionRolesTest, DownloadOnlyDeniesAllNetworkingRolesExceptDownload) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http", "https"};
    build.p2p_enabled = true;
    SessionRoles roles;  // download=true, all others false
    EXPECT_FALSE(session_role_listening_required(roles));
    EXPECT_TRUE(validate_session_roles(roles, build).ok());

    auto policy = make_session_role_policy(roles, build);
    EXPECT_TRUE(policy->query(CapabilityRequest{"role.download"}).allowed);
    EXPECT_TRUE(policy->query(CapabilityRequest{"", "http://127.0.0.1/a"}).allowed);
    for (auto role : {SessionRole::Discovery, SessionRole::Announce,
                      SessionRole::Upload}) {
        const auto decision = policy->query(
            CapabilityRequest{session_role_capability(role)});
        EXPECT_FALSE(decision.allowed) << session_role_name(role);
        EXPECT_EQ(decision.denied_by, CapabilityLayer::InstancePolicy);
        EXPECT_EQ(decision.reason_code, "policy_disabled");
    }
    EXPECT_EQ(session_role_capability(SessionRole::Download), "role.download");
}

TEST(SessionRolesTest, DiscoveryAnnounceAndUploadRequireListeningAndP2PBuild) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http"};
    build.p2p_enabled = false;
    SessionRoles roles{true, true, true, true};
    EXPECT_TRUE(session_role_listening_required(roles));
    EXPECT_EQ(validate_session_roles(roles, build).diagnostics.size(), 3u);
    // Build layer denies P2P roles before instance policy.
    auto policy = make_session_role_policy(roles, build);
    EXPECT_EQ(policy->query(CapabilityRequest{"p2p.discovery"}).denied_by,
              CapabilityLayer::Build);
    EXPECT_EQ(policy->query(CapabilityRequest{"p2p.announce"}).reason_code,
              "not_compiled");
    EXPECT_EQ(policy->query(CapabilityRequest{"p2p.upload"}).reason_code,
              "not_compiled");

    build.p2p_enabled = true;
    EXPECT_TRUE(validate_session_roles(roles, build).ok());
    policy = make_session_role_policy(roles, build);
    EXPECT_TRUE(policy->query(CapabilityRequest{"p2p.discovery"}).allowed);
    EXPECT_TRUE(policy->query(CapabilityRequest{"p2p.announce"}).allowed);
    EXPECT_TRUE(policy->query(CapabilityRequest{"p2p.upload"}).allowed);
}

TEST(SessionRolesTest, IndividualRoleIsolationAndDownloadDisabled) {
    InstanceConfigCapabilities build;
    build.enabled_protocols = {"http"};
    build.p2p_enabled = true;

    SessionRoles announce_only{false, false, true, false};
    EXPECT_TRUE(session_role_listening_required(announce_only));
    auto policy = make_session_role_policy(announce_only, build);
    EXPECT_FALSE(policy->query(CapabilityRequest{"role.download"}).allowed);
    EXPECT_FALSE(policy->authorize_task_url("http://127.0.0.1/a", "").allowed);
    EXPECT_TRUE(policy->query(CapabilityRequest{"p2p.announce"}).allowed);
    EXPECT_FALSE(policy->query(CapabilityRequest{"p2p.discovery"}).allowed);
    EXPECT_FALSE(policy->query(CapabilityRequest{"p2p.upload"}).allowed);

    InstanceConfigCapabilities empty_build;
    empty_build.enabled_protocols.clear();
    SessionRoles download_only{false, true, false, false};
    EXPECT_EQ(validate_session_roles(download_only, empty_build).diagnostics.size(),
              1u);
}

TEST(SessionRolesTest, UnknownRoleFallsBackToUnknownNameAndCapability) {
    const auto invalid = static_cast<SessionRole>(99);
    EXPECT_STREQ(session_role_name(invalid), "unknown");
    EXPECT_EQ(session_role_capability(invalid), "role.unknown");
    EXPECT_STREQ(session_role_name(SessionRole::Discovery), "discovery");
    EXPECT_STREQ(session_role_name(SessionRole::Upload), "upload");
}

}  // namespace
}  // namespace falcon
