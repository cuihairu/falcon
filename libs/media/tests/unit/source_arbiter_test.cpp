/**
 * @file source_arbiter_test.cpp
 * @brief MED-010 CDN / origin / node selection and origin fallback tests
 */

#include <falcon/media/source_arbiter.hpp>

#include <gtest/gtest.h>

namespace falcon::media {
namespace {

constexpr std::uint64_t kNow = 1'700'000'000;

SourceCandidate make_candidate(const std::string& id,
                               MediaSourceRole role,
                               double latency_ms = 10.0,
                               double throughput_bps = 8'000'000.0) {
    SourceCandidate c;
    c.id = id;
    c.role = role;
    c.authorized = true;
    c.available = true;
    c.expires_at_epoch = kNow + 3600;
    c.base_latency_ms = latency_ms;
    c.throughput_bps = throughput_bps;
    return c;
}

SourceOutcome slow_success(double latency_ms, std::uint64_t bytes = 4096) {
    SourceOutcome o;
    o.success = true;
    o.latency_ms = latency_ms;
    o.bytes = bytes;
    return o;
}

SourceOutcome fast_success(double latency_ms, std::uint64_t bytes = 4096) {
    return slow_success(latency_ms, bytes);
}

} // namespace

TEST(MediaSourceArbiterTest, CacheWinsOverCdnOriginAndNode) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("cache", MediaSourceRole::Cache));
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn, 1.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin));
    arbiter.register_candidate(make_candidate("node", MediaSourceRole::SwarmNode));
    const auto decision = arbiter.select(4096, kNow);
    ASSERT_TRUE(decision.ok());
    EXPECT_EQ(decision.source_id, "cache");
    EXPECT_EQ(decision.role, MediaSourceRole::Cache);
    EXPECT_FALSE(decision.origin_fallback);
}

TEST(MediaSourceArbiterTest, CdnPreferredOverOriginAndNodeForSmallChunk) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn, 40.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              60.0));
    arbiter.register_candidate(make_candidate("node", MediaSourceRole::SwarmNode,
                                              30.0, 1'000'000.0));
    const auto decision = arbiter.select(4096, kNow);
    EXPECT_EQ(decision.source_id, "cdn");
    EXPECT_EQ(decision.role, MediaSourceRole::Cdn);
    EXPECT_FALSE(decision.origin_fallback);
}

TEST(MediaSourceArbiterTest, HighThroughputNodeWinsLargeChunk) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn,
                                              10.0, 1'000'000.0));
    arbiter.register_candidate(make_candidate("node", MediaSourceRole::SwarmNode,
                                              40.0, 50'000'000.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              30.0, 2'000'000.0));
    const auto decision = arbiter.select(8 * 1024 * 1024, kNow);
    EXPECT_EQ(decision.source_id, "node");
    EXPECT_EQ(decision.role, MediaSourceRole::SwarmNode);
    EXPECT_FALSE(decision.origin_fallback);
}

TEST(MediaSourceArbiterTest, SlowNodeOutcomeDemotesAndFallsBackToOrigin) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn, 20.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              80.0));
    EXPECT_EQ(arbiter.select(4096, kNow).source_id, "cdn");

    arbiter.record_outcome("cdn", slow_success(480.0));
    EXPECT_TRUE(arbiter.stats("cdn").demoted);
    EXPECT_EQ(arbiter.slow_demotion_count(), 1u);

    const auto decision = arbiter.select(4096, kNow);
    EXPECT_EQ(decision.source_id, "origin");
    EXPECT_EQ(decision.role, MediaSourceRole::Origin);
    EXPECT_TRUE(decision.origin_fallback);
    EXPECT_EQ(decision.fallback_reason, FallbackReason::SlowSource);
    EXPECT_EQ(arbiter.origin_fallback_count(), 1u);
}

TEST(MediaSourceArbiterTest, DisconnectDemotesAndFallsBackToOrigin) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("node", MediaSourceRole::SwarmNode,
                                              5.0, 100'000'000.0));
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn,
                                              30.0, 2'000'000.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              60.0));
    ASSERT_EQ(arbiter.select(1024 * 1024, kNow).source_id, "node");

    SourceOutcome disconnected;
    disconnected.success = false;
    disconnected.disconnected = true;
    disconnected.latency_ms = 120.0;
    arbiter.record_outcome("node", disconnected);
    EXPECT_EQ(arbiter.disconnect_demotion_count(), 1u);

    const auto decision = arbiter.select(1024 * 1024, kNow);
    EXPECT_EQ(decision.role, MediaSourceRole::Cdn);
    EXPECT_FALSE(decision.origin_fallback);

    SourceOutcome cdn_disconnect;
    cdn_disconnect.disconnected = true;
    arbiter.record_outcome("cdn", cdn_disconnect);
    const auto origin = arbiter.select(1024 * 1024, kNow);
    EXPECT_EQ(origin.source_id, "origin");
    EXPECT_TRUE(origin.origin_fallback);
    EXPECT_EQ(origin.fallback_reason, FallbackReason::Disconnect);
    EXPECT_EQ(arbiter.disconnect_demotion_count(), 2u);
}

TEST(MediaSourceArbiterTest, TimeoutFallsBackToOrigin) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn, 5.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              60.0));
    SourceOutcome timeout;
    timeout.timed_out = true;
    timeout.latency_ms = 3000.0;
    arbiter.record_outcome("cdn", timeout);
    const auto decision = arbiter.select(4096, kNow);
    EXPECT_EQ(decision.source_id, "origin");
    EXPECT_TRUE(decision.origin_fallback);
    EXPECT_EQ(decision.fallback_reason, FallbackReason::Timeout);
    EXPECT_EQ(arbiter.timeout_demotion_count(), 1u);
}

TEST(MediaSourceArbiterTest, FastSuccessRestoresDemotedNode) {
    MediaSourceArbiter arbiter;
    arbiter.register_candidate(make_candidate("cdn", MediaSourceRole::Cdn, 10.0));
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              80.0));
    arbiter.record_outcome("cdn", slow_success(500.0));
    EXPECT_EQ(arbiter.select(4096, kNow).source_id, "origin");

    arbiter.record_outcome("cdn", fast_success(15.0));
    EXPECT_FALSE(arbiter.stats("cdn").demoted);
    const auto decision = arbiter.select(4096, kNow);
    EXPECT_EQ(decision.source_id, "cdn");
    EXPECT_FALSE(decision.origin_fallback);
    EXPECT_EQ(arbiter.origin_fallback_count(), 1u);
}

TEST(MediaSourceArbiterTest, UnauthorizedExpiredAndDisabledSourcesIgnored) {
    MediaSourceArbiter arbiter;
    auto unauth = make_candidate("cdn-unauth", MediaSourceRole::Cdn, 1.0);
    unauth.authorized = false;
    arbiter.register_candidate(unauth);
    auto expired = make_candidate("cdn-expired", MediaSourceRole::Cdn, 1.0);
    expired.expires_at_epoch = kNow;
    arbiter.register_candidate(expired);
    auto offline = make_candidate("node-offline", MediaSourceRole::SwarmNode,
                                  1.0, 999'000'000.0);
    offline.available = false;
    arbiter.register_candidate(offline);
    arbiter.register_candidate(make_candidate("origin", MediaSourceRole::Origin,
                                              90.0));

    const auto decision = arbiter.select(4096, kNow);
    EXPECT_EQ(decision.source_id, "origin");
    EXPECT_TRUE(decision.origin_fallback);
    EXPECT_EQ(decision.fallback_reason, FallbackReason::SourceUnavailable);
}

TEST(MediaSourceArbiterTest, NoEligibleSourceReturnsRejection) {
    MediaSourceArbiter arbiter;
    auto origin = make_candidate("origin", MediaSourceRole::Origin);
    origin.authorized = false;
    arbiter.register_candidate(origin);
    EXPECT_FALSE(arbiter.select(4096, kNow).ok());

    arbiter.remove_candidate("origin");
    EXPECT_EQ(arbiter.candidate_count(), 0u);
    EXPECT_FALSE(arbiter.has_stats("origin"));
}

} // namespace falcon::media
