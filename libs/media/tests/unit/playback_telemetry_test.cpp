/**
 * @file playback_telemetry_test.cpp
 * @brief MED-015 playback telemetry and credential redaction tests
 */

#include <falcon/media/playback_telemetry.hpp>

#include <gtest/gtest.h>

#include <string>

namespace falcon {
namespace {

TEST(MediaPlaybackTelemetryTest, FirstFrameIsRecordedAndResettable) {
    MediaPlaybackTelemetry telemetry;
    EXPECT_FALSE(telemetry.snapshot().first_frame_recorded);
    telemetry.record_first_frame(142);
    EXPECT_TRUE(telemetry.snapshot().first_frame_recorded);
    EXPECT_EQ(telemetry.snapshot().first_frame_ms, 142u);
    telemetry.reset();
    EXPECT_FALSE(telemetry.snapshot().first_frame_recorded);
    EXPECT_EQ(telemetry.snapshot().first_frame_ms, 0u);
}

TEST(MediaPlaybackTelemetryTest, RebufferCountTotalAndMax) {
    MediaPlaybackTelemetry telemetry;
    telemetry.record_rebuffer(120);
    telemetry.record_rebuffer(45);
    telemetry.record_rebuffer(310);
    const auto m = telemetry.snapshot();
    EXPECT_EQ(m.rebuffer_count, 3u);
    EXPECT_EQ(m.rebuffer_total_ms, 475u);
    EXPECT_EQ(m.rebuffer_max_ms, 310u);
}

TEST(MediaPlaybackTelemetryTest, SeekCountTotalAndMax) {
    MediaPlaybackTelemetry telemetry;
    telemetry.record_seek(15);
    telemetry.record_seek(88);
    const auto m = telemetry.snapshot();
    EXPECT_EQ(m.seek_count, 2u);
    EXPECT_EQ(m.seek_total_ms, 103u);
    EXPECT_EQ(m.seek_max_ms, 88u);
}

TEST(MediaPlaybackTelemetryTest, RecordsOriginVolumeFallbackAndCacheHits) {
    MediaPlaybackTelemetry telemetry;
    telemetry.record_chunk_served(ChunkSourceKind::Cache, 4096);
    telemetry.record_chunk_served(ChunkSourceKind::Cache, 2048);
    telemetry.record_chunk_served(ChunkSourceKind::Origin, 8192, true);
    telemetry.record_chunk_served(ChunkSourceKind::Swarm, 1024);
    telemetry.record_chunk_served(ChunkSourceKind::Unavailable, 0);
    const auto m = telemetry.snapshot();
    EXPECT_EQ(m.cache_hit_bytes, 6144u);
    EXPECT_EQ(m.cache_miss_bytes, 9216u);
    EXPECT_EQ(m.origin_bytes, 8192u);
    EXPECT_EQ(m.swarm_bytes, 1024u);
    EXPECT_EQ(m.origin_fallback_count, 1u);
    EXPECT_EQ(m.chunk_events, 5u);
    EXPECT_DOUBLE_EQ(m.cache_hit_ratio(), 6144.0 / 15360.0);
}

TEST(MediaPlaybackTelemetryTest, EmptyMetricsHaveZeroHitRatio) {
    MediaPlaybackTelemetry telemetry;
    EXPECT_DOUBLE_EQ(telemetry.snapshot().cache_hit_ratio(), 0.0);
    telemetry.record_chunk_served(ChunkSourceKind::Unavailable, 512);
    EXPECT_EQ(telemetry.snapshot().cache_hit_bytes, 0u);
    EXPECT_EQ(telemetry.snapshot().cache_miss_bytes, 0u);
    EXPECT_EQ(telemetry.snapshot().chunk_events, 1u);
}

TEST(MediaPlaybackTelemetryTest, JsonExportContainsOnlyNumericMetrics) {
    MediaPlaybackTelemetry telemetry;
    telemetry.record_first_frame(210);
    telemetry.record_rebuffer(30);
    telemetry.record_seek(55);
    telemetry.record_chunk_served(ChunkSourceKind::Cache, 1000);
    telemetry.record_chunk_served(ChunkSourceKind::Origin, 3000, true);
    const std::string json = telemetry.export_json();
    EXPECT_FALSE(json.empty());
    EXPECT_FALSE(contains_media_credential_like_text(json));
    for (const char* key : {
             "\"first_frame_ms\":210", "\"rebuffer_count\":1",
             "\"rebuffer_total_ms\":30", "\"seek_count\":1",
             "\"seek_max_ms\":55", "\"cache_hit_bytes\":1000",
             "\"origin_bytes\":3000", "\"origin_fallback_count\":1",
             "\"cache_hit_ratio\":0.25"}) {
        EXPECT_NE(json.find(key), std::string::npos) << key << " missing in " << json;
    }
    EXPECT_EQ(json.find("http"), std::string::npos);
}

TEST(MediaPlaybackTelemetryTest, CredentialLikeTextIsDetected) {
    EXPECT_FALSE(contains_media_credential_like_text(
        "first_frame_ms=120;cache_hit_bytes=4096"));
    for (const char* secret : {
             "Authorization: Bearer abc", "access_token=xyz",
             "password=hunter2", "api_key=123", "Cookie: sid=1",
             "https://cdn.example/key?secret=1", "client_secret=aaa"}) {
        EXPECT_TRUE(contains_media_credential_like_text(secret)) << secret;
    }
}

} // namespace
} // namespace falcon
