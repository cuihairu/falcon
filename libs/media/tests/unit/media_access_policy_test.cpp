// MED-007: account/app isolation for media read, upload and swarm sharing.
#include <falcon/media/media_access_policy.hpp>

#include <gtest/gtest.h>

namespace {

using namespace falcon::media;

MediaIdentity identity(const std::string& tenant = "t1",
                       const std::string& account = "a1",
                       const std::string& app = "app1") {
    return {tenant, account, app};
}

MediaGrant full_grant(const std::string& content = "lesson-1",
                      std::uint64_t expires = 2000) {
    return {content, true, true, true, expires};
}

TEST(MediaAccessPolicyTest, ExactIdentityIsAuthorized) {
    MediaAccessRegistry registry;
    ASSERT_TRUE(registry.grant(identity(), full_grant()));
    EXPECT_TRUE(registry.check_read(identity(), "lesson-1", 1000).ok());
    EXPECT_TRUE(registry.check_upload(identity(), "lesson-1", 1000).ok());
    EXPECT_TRUE(registry.check_share(identity(), "lesson-1", 1000).ok());
    EXPECT_EQ(registry.grant_count(), 1u);
}

TEST(MediaAccessPolicyTest, TenantAccountAndAppAreIsolated) {
    MediaAccessRegistry registry;
    ASSERT_TRUE(registry.grant(identity("t1", "a1", "app1"), full_grant()));

    EXPECT_EQ(registry.check_read(identity("t2", "a1", "app1"), "lesson-1", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
    EXPECT_EQ(registry.check_read(identity("t1", "a2", "app1"), "lesson-1", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
    EXPECT_EQ(registry.check_read(identity("t1", "a1", "app2"), "lesson-1", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
    EXPECT_EQ(registry.check_read(identity("t1", "a1", "app1"), "lesson-2", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
}

TEST(MediaAccessPolicyTest, ReadUploadAndShareAreSeparatelyGranted) {
    MediaAccessRegistry registry;
    MediaGrant read_only{"lesson-1", true, false, false, 2000};
    ASSERT_TRUE(registry.grant(identity(), read_only));
    EXPECT_TRUE(registry.check_read(identity(), "lesson-1", 1000).ok());
    EXPECT_EQ(registry.check_upload(identity(), "lesson-1", 1000).decision,
              MediaAccessDecision::NoUploadGrant);
    EXPECT_EQ(registry.check_share(identity(), "lesson-1", 1000).decision,
              MediaAccessDecision::NoShareGrant);
}

TEST(MediaAccessPolicyTest, ExpiredGrantDeniesAllOperations) {
    MediaAccessRegistry registry;
    ASSERT_TRUE(registry.grant(identity(), full_grant("lesson-1", 1500)));
    EXPECT_TRUE(registry.check_read(identity(), "lesson-1", 1499).ok());
    EXPECT_EQ(registry.check_read(identity(), "lesson-1", 1500).decision,
              MediaAccessDecision::ExpiredGrant);
    EXPECT_EQ(registry.check_upload(identity(), "lesson-1", 1600).decision,
              MediaAccessDecision::ExpiredGrant);
    EXPECT_EQ(registry.check_share(identity(), "lesson-1", 1600).decision,
              MediaAccessDecision::ExpiredGrant);
}

TEST(MediaAccessPolicyTest, RevokeSingleContentKeepsOtherGrants) {
    MediaAccessRegistry registry;
    ASSERT_TRUE(registry.grant(identity(), full_grant("lesson-1")));
    ASSERT_TRUE(registry.grant(identity(), full_grant("lesson-2")));
    registry.revoke(identity(), "lesson-1");

    EXPECT_EQ(registry.check_read(identity(), "lesson-1", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
    EXPECT_TRUE(registry.check_read(identity(), "lesson-2", 1000).ok());
    EXPECT_EQ(registry.grant_count(), 1u);
}

TEST(MediaAccessPolicyTest, RevokeAccountCascadesAcrossApps) {
    MediaAccessRegistry registry;
    ASSERT_TRUE(registry.grant(identity("t1", "a1", "app1"), full_grant("c1")));
    ASSERT_TRUE(registry.grant(identity("t1", "a1", "app2"), full_grant("c2")));
    ASSERT_TRUE(registry.grant(identity("t1", "a2", "app3"), full_grant("c3")));

    registry.revoke_all_for_account("t1", "a1");
    EXPECT_EQ(registry.grant_count(), 1u);
    EXPECT_EQ(registry.check_read(identity("t1", "a1", "app1"), "c1", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
    EXPECT_EQ(registry.check_read(identity("t1", "a1", "app2"), "c2", 1000).decision,
              MediaAccessDecision::NoMatchingGrant);
    EXPECT_TRUE(registry.check_read(identity("t1", "a2", "app3"), "c3", 1000).ok());
}

TEST(MediaAccessPolicyTest, MalformedIdentitiesAndWildcardsRejectedAtGrant) {
    MediaAccessRegistry registry;
    EXPECT_FALSE(registry.grant(identity("", "a1", "app1"), full_grant()));
    EXPECT_FALSE(registry.grant(identity("t1", "", "app1"), full_grant()));
    EXPECT_FALSE(registry.grant(identity("t1", "a1", ""), full_grant()));
    EXPECT_FALSE(registry.grant(identity(), full_grant("")));
    EXPECT_FALSE(registry.grant(identity(), full_grant("lesson-*")));
    EXPECT_FALSE(registry.grant(identity(), full_grant("lesson-1", 0)));
    EXPECT_EQ(registry.grant_count(), 0u);
    EXPECT_EQ(registry.check_read(identity("", "a1", "app1"), "lesson-1", 1000).decision,
              MediaAccessDecision::InvalidIdentity);
}

} // namespace
