// MED-003: versioned content manifests, overlap/gap/expiry/rollback rejection.
#include <falcon/media/versioned_manifest_catalog.hpp>

#include <gtest/gtest.h>

#include <string>

namespace {

using namespace falcon::media;

ContentManifest make_manifest(ContentVersion version = 1,
                              std::uint64_t expires = 2000,
                              const std::string& issuer = "issuer-a",
                              const std::string& content_id = "course-001") {
    ContentManifest m;
    m.issuer = issuer;
    m.content_id = content_id;
    m.version = version;
    m.total_size = 200;
    m.expires_at_epoch = expires;
    m.chunks = {
        {0, 0, 100, std::string(64, 'a')},
        {1, 100, 100, std::string(64, 'b')},
    };
    return m;
}

TEST(VersionedManifestCatalogTest, RegisterAndLookupVersions) {
    VersionedManifestCatalog catalog;
    ASSERT_TRUE(catalog.register_manifest(make_manifest(1), 1000).ok());
    ASSERT_TRUE(catalog.register_manifest(make_manifest(2), 1000).ok());
    EXPECT_EQ(catalog.manifest_count(), 2u);

    const auto* v1 = catalog.find_manifest("course-001", 1, 1000);
    const auto* v2 = catalog.find_manifest("course-001", 2, 1000);
    ASSERT_NE(v1, nullptr);
    ASSERT_NE(v2, nullptr);
    EXPECT_EQ(v1->version, 1u);
    EXPECT_EQ(v2->version, 2u);
    EXPECT_EQ(catalog.latest_version("course-001", 1000), 2u);
    EXPECT_TRUE(catalog.is_version_current("course-001", 2, 1000));
    EXPECT_FALSE(catalog.is_version_current("course-001", 1, 1000));
    EXPECT_EQ(catalog.find_manifest("course-001", 3, 1000), nullptr);
}

TEST(VersionedManifestCatalogTest, RejectsOverlapAndGapAndOutOfBounds) {
    VersionedManifestCatalog catalog;
    {
        auto m = make_manifest();
        m.chunks[1].offset = 90;
        EXPECT_EQ(catalog.register_manifest(m, 1000).error,
                  ManifestRegisterError::InvalidManifest);
    }
    {
        auto m = make_manifest();
        m.chunks[1].offset = 110;
        EXPECT_EQ(catalog.register_manifest(m, 1000).error,
                  ManifestRegisterError::InvalidManifest);
    }
    {
        auto m = make_manifest();
        m.chunks[1].length = 150;
        EXPECT_EQ(catalog.register_manifest(m, 1000).error,
                  ManifestRegisterError::InvalidManifest);
    }
    EXPECT_EQ(catalog.manifest_count(), 0u);
}

TEST(VersionedManifestCatalogTest, RejectsExpiredVersion) {
    VersionedManifestCatalog catalog;
    EXPECT_EQ(catalog.register_manifest(make_manifest(1, 1000), 1000).error,
              ManifestRegisterError::ExpiredAtRegistration);
    EXPECT_EQ(catalog.register_manifest(make_manifest(1, 900), 1000).error,
              ManifestRegisterError::ExpiredAtRegistration);
    EXPECT_EQ(catalog.manifest_count(), 0u);
}

TEST(VersionedManifestCatalogTest, RejectsOlderVersionAndSameVersionConflict) {
    VersionedManifestCatalog catalog;
    ASSERT_TRUE(catalog.register_manifest(make_manifest(5), 1000).ok());
    EXPECT_EQ(catalog.register_manifest(make_manifest(4), 1000).error,
              ManifestRegisterError::OlderVersion);

    auto conflict = make_manifest(5);
    conflict.chunks[0].sha256 = std::string(64, 'z');
    EXPECT_EQ(catalog.register_manifest(conflict, 1000).error,
              ManifestRegisterError::VersionConflict);
    EXPECT_EQ(catalog.manifest_count(), 1u);
    EXPECT_EQ(catalog.find_manifest("course-001", 5, 1000)->chunks[0].sha256,
              std::string(64, 'a'));
}

TEST(VersionedManifestCatalogTest, IdempotentReRegistration) {
    VersionedManifestCatalog catalog;
    const auto manifest = make_manifest(3);
    EXPECT_TRUE(catalog.register_manifest(manifest, 1000).ok());
    EXPECT_TRUE(catalog.register_manifest(manifest, 1000).ok());
    EXPECT_EQ(catalog.manifest_count(), 1u);
    EXPECT_EQ(manifest_fingerprint(manifest), manifest_fingerprint(manifest));
}

TEST(VersionedManifestCatalogTest, RejectsDifferentIssuerForSameContent) {
    VersionedManifestCatalog catalog;
    ASSERT_TRUE(catalog.register_manifest(make_manifest(1, 2000, "issuer-a"), 1000).ok());
    EXPECT_EQ(catalog.register_manifest(make_manifest(2, 2000, "issuer-b"), 1000).error,
              ManifestRegisterError::IssuerMismatch);
    EXPECT_EQ(catalog.latest_version("course-001", 1000), 1u);
}

TEST(VersionedManifestCatalogTest, ExpiredVersionsDisappearFromLookup) {
    VersionedManifestCatalog catalog;
    ASSERT_TRUE(catalog.register_manifest(make_manifest(1, 1500), 1000).ok());
    ASSERT_TRUE(catalog.register_manifest(make_manifest(2, 2500), 1000).ok());
    EXPECT_EQ(catalog.latest_version("course-001", 1600), 2u);
    EXPECT_EQ(catalog.find_manifest("course-001", 1, 1600), nullptr);
    EXPECT_EQ(catalog.latest_version("course-001", 2600), 0u);
    EXPECT_EQ(catalog.find_manifest("course-001", 2, 2600), nullptr);
    EXPECT_FALSE(catalog.is_version_current("course-001", 2, 2600));
}

TEST(VersionedManifestCatalogTest, ContentsAreIsolated) {
    VersionedManifestCatalog catalog;
    ASSERT_TRUE(catalog.register_manifest(make_manifest(1, 2000, "issuer-a", "c1"), 1000).ok());
    ASSERT_TRUE(catalog.register_manifest(make_manifest(9, 2000, "issuer-b", "c2"), 1000).ok());
    EXPECT_EQ(catalog.manifest_count(), 2u);
    EXPECT_EQ(catalog.latest_version("c1", 1000), 1u);
    EXPECT_EQ(catalog.latest_version("c2", 1000), 9u);
    EXPECT_EQ(catalog.latest_version("c3", 1000), 0u);
}

} // namespace
