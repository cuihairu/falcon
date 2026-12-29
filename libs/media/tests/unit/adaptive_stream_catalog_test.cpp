/**
 * @file adaptive_stream_catalog_test.cpp
 * @brief MED-020 HLS/DASH manifest, bitrate and chunk-version isolation tests
 */

#include <falcon/media/adaptive_stream_catalog.hpp>

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace falcon::media {
namespace {

constexpr std::uint64_t kNow = 1000;
constexpr std::uint64_t kExpiry = 5000;

AdaptiveVariant make_variant(std::uint64_t bitrate, std::uint64_t chunk_version,
                             std::uint64_t total_size = 4096,
                             std::uint32_t chunk_count = 2) {
    AdaptiveVariant variant;
    variant.bitrate_bps = bitrate;
    variant.chunk_version = chunk_version;
    variant.total_size = total_size;
    for (std::uint32_t i = 0; i < chunk_count; ++i) {
        ContentChunk chunk;
        chunk.index = i;
        chunk.offset = static_cast<std::uint64_t>(i) * (total_size / chunk_count);
        chunk.length = total_size / chunk_count;
        chunk.sha256 = std::string(64, static_cast<char>('a' + bitrate % 26));
        variant.chunks.push_back(chunk);
        variant.segment_uris.push_back(
            "https://segments.example/" + std::to_string(bitrate) + "/seg" +
            std::to_string(i) + ".m4s");
    }
    return variant;
}

AdaptiveStreamManifest make_manifest(
    AdaptiveStreamFormat format = AdaptiveStreamFormat::Hls,
    const std::string& content_id = "movie-1",
    const std::string& manifest_id = "master.m3u8",
    std::uint64_t version = 1) {
    AdaptiveStreamManifest manifest;
    manifest.format = format;
    manifest.issuer = "issuer-1";
    manifest.content_id = content_id;
    manifest.manifest_id = manifest_id;
    manifest.manifest_version = version;
    manifest.expires_at_epoch = kExpiry;
    manifest.variants = {make_variant(800000, 1), make_variant(1500000, 2)};
    return manifest;
}

AdaptiveChunkRequest make_request(
    AdaptiveStreamFormat format = AdaptiveStreamFormat::Hls,
    const std::string& content_id = "movie-1",
    const std::string& manifest_id = "master.m3u8",
    std::uint64_t version = 1,
    std::uint64_t bitrate = 800000,
    std::uint64_t chunk_version = 1,
    std::uint32_t chunk_index = 0) {
    return {format, content_id, manifest_id, version, bitrate,
            chunk_version, chunk_index, false};
}

MediaIdentity identity(const std::string& tenant = "tenant-1",
                       const std::string& account = "account-1",
                       const std::string& app = "app-1") {
    return {tenant, account, app};
}

void grant_authorized(MediaAccessRegistry& access, bool share = true) {
    MediaGrant grant;
    grant.content_id = "movie-1";
    grant.may_read = true;
    grant.may_share_to_swarm = share;
    grant.expires_at_epoch = kExpiry;
    EXPECT_TRUE(access.grant(identity(), grant));
}

TEST(AdaptiveStreamCatalogTest, HlsAndDashIsolateKeysForSameContent) {
    AdaptiveStreamCatalog catalog;
    EXPECT_EQ(catalog.register_manifest(make_manifest(AdaptiveStreamFormat::Hls),
                                        kNow), "ok");
    EXPECT_EQ(catalog.register_manifest(
                  make_manifest(AdaptiveStreamFormat::Dash, "movie-1",
                                "manifest.mpd", 1), kNow), "ok");
    MediaAccessRegistry access;
    grant_authorized(access);
    const auto hls = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls), identity(), access, kNow);
    const auto dash = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Dash, "movie-1", "manifest.mpd"),
        identity(), access, kNow);
    ASSERT_TRUE(hls.allowed) << hls.reason_code;
    ASSERT_TRUE(dash.allowed) << dash.reason_code;
    EXPECT_NE(hls.cache_key, dash.cache_key);
    EXPECT_NE(hls.coalescer_key, dash.coalescer_key);
    EXPECT_EQ(catalog.manifest_count(), 2u);
    EXPECT_EQ(catalog.variant_count(), 4u);
}

TEST(AdaptiveStreamCatalogTest, BitrateAndChunkVersionIsolation) {
    AdaptiveStreamCatalog catalog;
    ASSERT_EQ(catalog.register_manifest(make_manifest(), kNow), "ok");
    MediaAccessRegistry access;
    grant_authorized(access);
    const auto low = catalog.authorize_chunk(make_request(), identity(), access, kNow);
    const auto high = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 1,
                     1500000, 2, 0),
        identity(), access, kNow);
    const auto next = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 1,
                     800000, 1, 1),
        identity(), access, kNow);
    ASSERT_TRUE(low.allowed) << low.reason_code;
    ASSERT_TRUE(high.allowed) << high.reason_code;
    ASSERT_TRUE(next.allowed) << next.reason_code;
    EXPECT_NE(low.cache_key, high.cache_key);
    EXPECT_NE(low.cache_key, next.cache_key);
    EXPECT_NE(low.coalescer_key, high.coalescer_key);
    EXPECT_EQ(low.descriptor.offset, 0u);
    EXPECT_EQ(low.descriptor.length, 2048u);
    EXPECT_EQ(next.descriptor.offset, 2048u);
    EXPECT_EQ(high.descriptor.sha256,
              std::string(64, static_cast<char>('a' + 1500000 % 26)));
}

TEST(AdaptiveStreamCatalogTest, ManifestVersionMustBeMonotonicAndConflictFree) {
    AdaptiveStreamCatalog catalog;
    EXPECT_EQ(catalog.register_manifest(make_manifest(), kNow), "ok");
    EXPECT_EQ(catalog.register_manifest(make_manifest(
                  AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 1), kNow),
              "older_or_duplicate_manifest_version");
    EXPECT_EQ(catalog.register_manifest(make_manifest(
                  AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 0), kNow),
              "invalid_adaptive_manifest");
    EXPECT_EQ(catalog.register_manifest(make_manifest(
                  AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 2), kNow),
              "ok");
    MediaAccessRegistry access;
    grant_authorized(access);
    EXPECT_EQ(catalog.authorize_chunk(make_request(), identity(), access, kNow)
                  .reason_code, "stale_manifest_version");
    const auto updated = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 2),
        identity(), access, kNow);
    ASSERT_TRUE(updated.allowed) << updated.reason_code;
    EXPECT_NE(updated.cache_key,
              adaptive_variant_cache_key(make_request(
                  AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 1)));
}

TEST(AdaptiveStreamCatalogTest, OriginalReadAndShareAuthorizationPreserved) {
    AdaptiveStreamCatalog catalog;
    ASSERT_EQ(catalog.register_manifest(make_manifest(), kNow), "ok");
    MediaAccessRegistry access;
    grant_authorized(access, false);
    EXPECT_EQ(catalog.authorize_chunk(make_request(), identity("tenant-1",
              "other-account", "app-1"), access, kNow).reason_code,
              "read_no_matching_grant");
    MediaGrant read_only;
    read_only.content_id = "movie-1";
    read_only.may_read = true;
    read_only.expires_at_epoch = kExpiry;
    MediaAccessRegistry read_only_access;
    ASSERT_TRUE(read_only_access.grant(identity(), read_only));
    const auto allowed = catalog.authorize_chunk(make_request(), identity(),
                                                 read_only_access, kNow);
    ASSERT_TRUE(allowed.allowed) << allowed.reason_code;
    auto shared = make_request();
    shared.allow_swarm_share = true;
    EXPECT_EQ(catalog.authorize_chunk(shared, identity(), read_only_access,
                                      kNow).reason_code, "share_no_share_grant");

    MediaAccessRegistry expired_access;
    auto expired = read_only;
    expired.expires_at_epoch = kNow;
    ASSERT_TRUE(expired_access.grant(identity(), expired));
    EXPECT_EQ(catalog.authorize_chunk(make_request(), identity(),
                                      expired_access, kNow).reason_code,
              "read_grant_expired");
}

TEST(AdaptiveStreamCatalogTest, StaleExpiredAndUnknownRequestsRejected) {
    AdaptiveStreamCatalog catalog;
    EXPECT_EQ(catalog.register_manifest(make_manifest(), kExpiry + 1),
              "manifest_expired");
    ASSERT_EQ(catalog.register_manifest(make_manifest(), kNow), "ok");
    MediaAccessRegistry access;
    grant_authorized(access);
    EXPECT_EQ(catalog.authorize_chunk(make_request(
                  AdaptiveStreamFormat::Hls, "movie-1", "other.m3u8"),
                  identity(), access, kNow).reason_code, "unknown_manifest");
    EXPECT_EQ(catalog.authorize_chunk(make_request(), identity(), access,
                                      kExpiry).reason_code, "manifest_expired");
    EXPECT_EQ(catalog.authorize_chunk(
                  make_request(AdaptiveStreamFormat::Hls, "movie-1",
                               "master.m3u8", 1, 999000, 1),
                  identity(), access, kNow).reason_code, "unknown_variant");
    EXPECT_EQ(catalog.authorize_chunk(
                  make_request(AdaptiveStreamFormat::Hls, "movie-1",
                               "master.m3u8", 1, 800000, 99),
                  identity(), access, kNow).reason_code, "unknown_variant");
    EXPECT_EQ(catalog.authorize_chunk(
                  make_request(AdaptiveStreamFormat::Hls, "movie-1",
                               "master.m3u8", 1, 800000, 1, 9),
                  identity(), access, kNow).reason_code, "chunk_out_of_range");
}

TEST(AdaptiveStreamCatalogTest, InvalidManifestAndVariantRegistrationRejected) {
    AdaptiveStreamCatalog catalog;
    auto manifest = make_manifest();
    manifest.content_id.clear();
    EXPECT_EQ(catalog.register_manifest(manifest, kNow),
              "invalid_adaptive_manifest");
    manifest = make_manifest();
    manifest.variants.push_back(manifest.variants.front());
    EXPECT_EQ(catalog.register_manifest(manifest, kNow), "duplicate_variant");
    manifest = make_manifest();
    manifest.variants[0].segment_uris.pop_back();
    EXPECT_EQ(catalog.register_manifest(manifest, kNow),
              "invalid_adaptive_variant");
    manifest = make_manifest();
    manifest.variants[0].chunks[1].offset = 999999;
    EXPECT_EQ(catalog.register_manifest(manifest, kNow).substr(0, 22),
              "invalid_variant_chunks");
}

TEST(AdaptiveStreamCatalogTest, DelimiterLikeIdsNeverAliasVariantKeys) {
    AdaptiveStreamCatalog catalog;
    EXPECT_EQ(catalog.register_manifest(
                  make_manifest(AdaptiveStreamFormat::Hls, "movie|1",
                                "master|1", 1), kNow), "ok");
    EXPECT_EQ(catalog.register_manifest(
                  make_manifest(AdaptiveStreamFormat::Hls, "movie",
                                "1|master", 1), kNow), "ok");
    MediaAccessRegistry access;
    for (const auto& cid : {"movie|1", "movie"}) {
        MediaGrant grant;
        grant.content_id = cid;
        grant.may_read = true;
        grant.expires_at_epoch = kExpiry;
        ASSERT_TRUE(access.grant(identity(), grant));
    }
    const auto a = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls, "movie|1", "master|1"),
        identity(), access, kNow);
    const auto b = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls, "movie", "1|master"),
        identity(), access, kNow);
    ASSERT_TRUE(a.allowed) << a.reason_code;
    ASSERT_TRUE(b.allowed) << b.reason_code;
    EXPECT_NE(a.cache_key, b.cache_key);
}

TEST(AdaptiveStreamCatalogTest, CoalescerNeverMergesDistinctVariants) {
    AdaptiveStreamCatalog catalog;
    ASSERT_EQ(catalog.register_manifest(make_manifest(), kNow), "ok");
    MediaAccessRegistry access;
    grant_authorized(access);
    ChunkRequestCoalescer coalescer([](const ChunkKey& key) {
        return ChunkFetchOutcome{true, {1, 2, 3}, key.content_id};
    });
    const auto low = catalog.authorize_chunk(make_request(), identity(),
                                             access, kNow);
    const auto high = catalog.authorize_chunk(
        make_request(AdaptiveStreamFormat::Hls, "movie-1", "master.m3u8", 1,
                     1500000, 2, 0),
        identity(), access, kNow);
    ASSERT_TRUE(low.allowed && high.allowed);
    const auto r1 = coalescer.fetch(low.coalescer_key, ChunkRequestor::Playback);
    const auto r2 = coalescer.fetch(high.coalescer_key, ChunkRequestor::Download);
    EXPECT_TRUE(r1.success);
    EXPECT_TRUE(r2.success);
    EXPECT_EQ(coalescer.upstream_request_count(), 2u);
    EXPECT_NE(r1.error, r2.error);
}

} // namespace
} // namespace falcon::media
