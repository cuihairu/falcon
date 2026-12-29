// MED-006: playback deadline scheduling and first-frame/stall measurement.
#include <falcon/media/playback_scheduler.hpp>

#include <gtest/gtest.h>

#include <string>
#include <tuple>
#include <vector>

namespace {

using namespace falcon::media;

ContentManifest make_manifest() {
    ContentManifest m;
    m.issuer = "issuer-a";
    m.content_id = "movie-001";
    m.version = 1;
    m.total_size = 600;
    m.expires_at_epoch = 999999;
    for (int i = 0; i < 6; ++i) {
        m.chunks.push_back({static_cast<ChunkIndex>(i),
                            static_cast<std::uint64_t>(i) * 100,
                            100,
                            std::string(64, 'a')});
    }
    return m;
}

PlaybackBudget make_budget() {
    PlaybackBudget b;
    b.deadline_ms = 100;
    b.lookahead_bytes = 200;
    b.allow_origin = true;
    b.allow_swarm = false;
    b.now_epoch = 1000;
    return b;
}

TEST(PlaybackSchedulerTest, DeadlineRiskPrioritizesCurrentHoleUnderBackgroundLoad) {
    PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
    PlaybackTick tick;
    tick.now_ms = 1000;
    tick.cursor_offset = 50;
    tick.available_ahead_bytes = 0;
    tick.background_bytes_per_tick = 4096;
    tick.frame_deadline_ms = 80;

    const auto decision = scheduler.decide(make_manifest(), tick);
    EXPECT_EQ(decision.action, ScheduleAction::FetchCurrentHole);
    EXPECT_EQ(decision.chunk_index, 0u);
    EXPECT_TRUE(decision.deadline_at_risk);
    EXPECT_EQ(decision.budget_ms, 100u);
}

TEST(PlaybackSchedulerTest, LowBackgroundLoadDefersLookaheadAndPrefetches) {
    PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
    const auto manifest = make_manifest();
    PlaybackTick tick;
    tick.now_ms = 1000;
    tick.cursor_offset = 0;
    tick.has_request_offset = true;
    tick.request_offset = 150; // within [100, 300) lookahead window
    tick.available_ahead_bytes = 300;
    tick.background_bytes_per_tick = 0;
    tick.frame_deadline_ms = 40;

    EXPECT_EQ(scheduler.decide(manifest, tick).action, ScheduleAction::DeferToBackground);

    tick.request_offset = 350; // prefetch beyond lookahead
    const auto prefetch = scheduler.decide(manifest, tick);
    EXPECT_EQ(prefetch.action, ScheduleAction::Prefetch);
    EXPECT_EQ(prefetch.chunk_index, 3u);
    EXPECT_FALSE(prefetch.deadline_at_risk);
    EXPECT_EQ(prefetch.budget_ms, 50u);

    tick.background_bytes_per_tick = 8192;
    tick.request_offset = 150;
    EXPECT_EQ(scheduler.decide(manifest, tick).action, ScheduleAction::FetchLookahead);
    tick.request_offset = 350;
    EXPECT_EQ(scheduler.decide(manifest, tick).action, ScheduleAction::None);
}

TEST(PlaybackSchedulerTest, CurrentHoleAlwaysOutranksPrefetch) {
    PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
    const auto manifest = make_manifest();
    PlaybackTick tick;
    tick.now_ms = 1000;
    tick.cursor_offset = 10;
    tick.available_ahead_bytes = 400;
    tick.background_bytes_per_tick = 0;
    tick.frame_deadline_ms = 10;

    const auto decision = scheduler.decide(manifest, tick);
    EXPECT_EQ(decision.action, ScheduleAction::FetchCurrentHole);
    EXPECT_FALSE(decision.deadline_at_risk);
}

TEST(PlaybackSchedulerTest, ExpiredOrInvalidManifestYieldsNone) {
    PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
    PlaybackTick tick;
    tick.now_ms = 2000;
    tick.cursor_offset = 0;
    auto expired = make_manifest();
    expired.expires_at_epoch = 1500;
    EXPECT_EQ(scheduler.decide(expired, tick).action, ScheduleAction::None);

    auto broken = make_manifest();
    broken.chunks[1].offset = 95;
    tick.now_ms = 1000;
    EXPECT_EQ(scheduler.decide(broken, tick).action, ScheduleAction::None);
}

TEST(PlaybackSchedulerTest, FirstFrameAndStallTelemetry) {
    PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
    scheduler.record_stall_start(1100);
    scheduler.record_stall_start(1110); // duplicate does not double count
    scheduler.record_frame_arrival(1180, false);
    scheduler.record_frame_arrival(1260, false);

    const auto stats = scheduler.telemetry();
    EXPECT_TRUE(stats.first_frame_recorded);
    EXPECT_EQ(stats.first_frame_ms, 180u);
    EXPECT_EQ(stats.frame_count, 2u);
    EXPECT_EQ(stats.stall_count, 1u);
    EXPECT_EQ(stats.total_stall_ms, 80u);
    EXPECT_EQ(stats.max_stall_ms, 80u);
}

TEST(PlaybackSchedulerTest, FrameArrivalWithStalledFlagCountsStall) {
    PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
    scheduler.record_frame_arrival(1045, false);
    scheduler.record_frame_arrival(1120, true); // stall begins at this frame
    scheduler.record_frame_arrival(1200, false); // 80 ms stall

    const auto stats = scheduler.telemetry();
    EXPECT_EQ(stats.first_frame_ms, 45u);
    EXPECT_EQ(stats.frame_count, 3u);
    EXPECT_EQ(stats.stall_count, 1u);
    EXPECT_EQ(stats.total_stall_ms, 80u);
}

TEST(PlaybackSchedulerTest, SimulatedConcurrentBackgroundLoadMeasurement) {
    const auto manifest = make_manifest();

    auto simulate = [&](std::uint64_t background_bytes) {
        PlaybackDeadlineScheduler scheduler(make_budget(), 1000);
        DeadlineMs now = 1000;
        std::uint64_t ahead = 0;
        int risk_ticks = 0;
        int first_frame_tick = -1;
        for (int tick = 0; tick < 40; ++tick) {
            PlaybackTick state;
            state.now_ms = now;
            state.cursor_offset = 0;
            state.available_ahead_bytes = ahead;
            state.background_bytes_per_tick = background_bytes;
            state.frame_deadline_ms = 50;
            const auto decision = scheduler.decide(manifest, state);
            if (decision.deadline_at_risk) ++risk_ticks;
            ahead += decision.action == ScheduleAction::FetchCurrentHole ? 100 : 20;
            now += 5;
            if (first_frame_tick < 0 && ahead >= 100) {
                first_frame_tick = tick;
                scheduler.record_frame_arrival(now, false);
            }
            if (tick == 12) scheduler.record_stall_start(now);
            if (tick == 16) scheduler.record_frame_arrival(now, false);
        }
        return std::make_tuple(risk_ticks, first_frame_tick, scheduler.telemetry());
    };

    const auto [light_risk, light_first, light_stats] = simulate(0);
    const auto [heavy_risk, heavy_first, heavy_stats] = simulate(8192);
    EXPECT_LT(light_risk, heavy_risk);
    EXPECT_GE(light_first, 0);
    EXPECT_GE(heavy_first, 0);
    EXPECT_EQ(light_stats.stall_count, 1u);
    EXPECT_EQ(heavy_stats.stall_count, 1u);
    EXPECT_EQ(light_stats.total_stall_ms, 20u);
    EXPECT_EQ(heavy_stats.total_stall_ms, 20u);
    EXPECT_GT(light_stats.first_frame_ms, 0u);
    EXPECT_GT(heavy_stats.first_frame_ms, 0u);
}

} // namespace
