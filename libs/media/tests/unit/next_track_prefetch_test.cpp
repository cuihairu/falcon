/**
 * @file next_track_prefetch_test.cpp
 * @brief MED-021 next-track prefetch and stale-read release tests
 */

#include <falcon/media/next_track_prefetch.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace falcon {
namespace {

std::vector<PrefetchTrack> queue() {
    return {
        {"track-a", "content-a", 1, 0, 64},
        {"track-b", "content-b", 1, 0, 128},
        {"track-c", "content-c", 1, 0, 96},
    };
}

std::vector<std::uint8_t> payload(std::size_t n, unsigned char seed) {
    return std::vector<std::uint8_t>(n, seed);
}

PrefetchOutcome fetch_bytes(const PrefetchTrack& track,
                            unsigned char seed = 0x5a) {
    return {true, track.track_id, payload(static_cast<std::size_t>(track.bytes), seed), ""};
}

TEST(NextTrackPrefetchTest, PrefetchesNextTrackAndConsumesOnSwitch) {
    MediaQuotaManager quota(1024);
    NextTrackPrefetchCoordinator coordinator(
        [](const PrefetchTrack& t) { return fetch_bytes(t); }, quota, 512);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error)) << error;
    EXPECT_EQ(coordinator.active_track(), "track-a");
    EXPECT_EQ(coordinator.next_track_id(), "track-b");

    const auto result = coordinator.prefetch_next();
    ASSERT_TRUE(result.allowed) << result.reason_code;
    EXPECT_EQ(result.track_id, "track-b");
    EXPECT_EQ(result.reserved_bytes, 128u);
    EXPECT_EQ(quota.used_bytes(), 128u);
    EXPECT_TRUE(coordinator.has_prefetched("track-b"));
    EXPECT_EQ(coordinator.prefetch_next().reason_code, "already_prefetched");

    std::vector<std::uint8_t> bytes;
    ASSERT_TRUE(coordinator.select_current("track-b", error)) << error;
    ASSERT_TRUE(coordinator.take_prefetched("track-b", bytes, error)) << error;
    EXPECT_EQ(bytes.size(), 128u);
    EXPECT_FALSE(coordinator.has_prefetched("track-b"));
    // Ownership transferred to caller; quota stays until caller releases.
    EXPECT_TRUE(quota.contains("prefetch:track-b"));
    EXPECT_TRUE(quota.release("prefetch:track-b"));
    EXPECT_EQ(coordinator.next_track_id(), "track-c");
}

TEST(NextTrackPrefetchTest, TrackSwitchReleasesStalePrefetchedReadsAndQuota) {
    MediaQuotaManager quota(1024);
    NextTrackPrefetchCoordinator coordinator(
        [](const PrefetchTrack& t) { return fetch_bytes(t); }, quota, 512);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error));
    ASSERT_TRUE(coordinator.prefetch_next().allowed);
    ASSERT_TRUE(coordinator.select_current("track-b", error));
    ASSERT_TRUE(coordinator.prefetch_next().allowed);
    EXPECT_EQ(quota.used_bytes(), 224u);
    EXPECT_TRUE(coordinator.has_prefetched("track-b"));
    EXPECT_TRUE(coordinator.has_prefetched("track-c"));

    ASSERT_TRUE(coordinator.select_current("track-a", error));
    EXPECT_EQ(coordinator.stale_release_count(), 2u);
    EXPECT_FALSE(coordinator.has_prefetched("track-b"));
    EXPECT_FALSE(coordinator.has_prefetched("track-c"));
    EXPECT_EQ(quota.used_bytes(), 0u);
    EXPECT_EQ(quota.allocation_count(), 0u);
    const auto events = coordinator.events();
    EXPECT_EQ(events.back().action, "release_stale");
}

TEST(NextTrackPrefetchTest, InFlightStaleFetchIsDiscardedAfterTrackSwitch) {
    MediaQuotaManager quota(1024);
    std::mutex mu;
    std::condition_variable cv;
    bool entered = false;
    std::atomic<bool> release_fetch{false};
    NextTrackPrefetchCoordinator coordinator(
        [&](const PrefetchTrack& t) {
            {
                std::lock_guard<std::mutex> lock(mu);
                entered = true;
            }
            cv.notify_all();
            while (!release_fetch.load()) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return fetch_bytes(t);
        },
        quota, 512);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error));

    std::thread prefetch([&] { coordinator.prefetch_next(); });
    {
        std::unique_lock<std::mutex> lock(mu);
        cv.wait(lock, [&] { return entered; });
    }
    ASSERT_TRUE(coordinator.select_current("track-b", error));
    release_fetch.store(true);
    prefetch.join();

    EXPECT_EQ(coordinator.discarded_fetch_count(), 1u);
    EXPECT_FALSE(coordinator.has_prefetched("track-b"));
    EXPECT_EQ(quota.used_bytes(), 0u);
    EXPECT_EQ(quota.allocation_count(), 0u);
}

TEST(NextTrackPrefetchTest, InsufficientQuotaReturnsExplicitErrorWithZeroSideEffect) {
    MediaQuotaManager quota(200);
    ASSERT_TRUE(quota.reserve("offline-pinned", 150, true).granted);
    NextTrackPrefetchCoordinator coordinator(
        [](const PrefetchTrack& t) { return fetch_bytes(t); }, quota, 512);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error));
    const auto result = coordinator.prefetch_next();
    EXPECT_FALSE(result.allowed);
    EXPECT_EQ(result.reason_code, "insufficient_space");
    EXPECT_EQ(quota.used_bytes(), 150u);
    EXPECT_FALSE(coordinator.has_prefetched("track-b"));
}

TEST(NextTrackPrefetchTest, BudgetAndQueueValidationRejectInvalidRequests) {
    MediaQuotaManager quota(1024);
    NextTrackPrefetchCoordinator coordinator(
        [](const PrefetchTrack& t) { return fetch_bytes(t); }, quota, 100);
    std::string error;
    EXPECT_FALSE(coordinator.set_queue({}, error));
    EXPECT_EQ(error, "empty_queue");
    auto bad = queue();
    bad[1].bytes = 0;
    EXPECT_FALSE(coordinator.set_queue(bad, error));
    EXPECT_EQ(error, "invalid_prefetch_track");
    bad = queue();
    bad[1].track_id = bad[0].track_id;
    EXPECT_FALSE(coordinator.set_queue(bad, error));
    EXPECT_EQ(error, "duplicate_track_id");
    ASSERT_TRUE(coordinator.set_queue(queue(), error));
    EXPECT_EQ(coordinator.select_current("unknown", error), false);
    EXPECT_EQ(error, "unknown_track");
    EXPECT_EQ(coordinator.prefetch_next().reason_code, "prefetch_budget_exceeded");
    EXPECT_EQ(quota.used_bytes(), 0u);
    ASSERT_TRUE(coordinator.select_current("track-c", error));
    EXPECT_EQ(coordinator.prefetch_next().reason_code, "no_next_track");
}

TEST(NextTrackPrefetchTest, FailedPrefetchReleasesQuotaAndAllowsRetry) {
    MediaQuotaManager quota(1024);
    std::atomic<int> attempts{0};
    NextTrackPrefetchCoordinator coordinator(
        [&](const PrefetchTrack& t) {
            if (++attempts == 1) return PrefetchOutcome{false, t.track_id, {}, "upstream_reset"};
            return fetch_bytes(t);
        },
        quota, 512);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error));
    const auto failed = coordinator.prefetch_next();
    EXPECT_FALSE(failed.allowed);
    EXPECT_EQ(failed.reason_code, "upstream_reset");
    EXPECT_EQ(quota.used_bytes(), 0u);
    const auto retry = coordinator.prefetch_next();
    ASSERT_TRUE(retry.allowed) << retry.reason_code;
    EXPECT_EQ(quota.used_bytes(), 128u);
}

TEST(NextTrackPrefetchTest, QueueReplacementReleasesAllPriorPrefetchReads) {
    MediaQuotaManager quota(1024);
    NextTrackPrefetchCoordinator coordinator(
        [](const PrefetchTrack& t) { return fetch_bytes(t); }, quota, 512);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error));
    ASSERT_TRUE(coordinator.prefetch_next().allowed);
    EXPECT_EQ(quota.used_bytes(), 128u);
    ASSERT_TRUE(coordinator.set_queue(
                    {{"new-a", "c1", 2, 0, 32}, {"new-b", "c2", 2, 0, 48}},
                    error)) << error;
    EXPECT_EQ(coordinator.active_track(), "new-a");
    EXPECT_EQ(coordinator.stale_release_count(), 1u);
    EXPECT_EQ(quota.used_bytes(), 0u);
    EXPECT_EQ(coordinator.next_track_id(), "new-b");
}

TEST(NextTrackPrefetchTest, ConcurrentSwitchAndPrefetchNeverLeaksQuota) {
    MediaQuotaManager quota(4096);
    NextTrackPrefetchCoordinator coordinator(
        [](const PrefetchTrack& t) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            return fetch_bytes(t, 0x11);
        },
        quota, 1024);
    std::string error;
    ASSERT_TRUE(coordinator.set_queue(queue(), error));
    std::vector<std::thread> workers;
    for (int i = 0; i < 12; ++i) {
        workers.emplace_back([&, i] {
            if (i % 2 == 0) {
                coordinator.prefetch_next();
            } else {
                coordinator.select_current(i % 3 == 1 ? "track-b" : "track-a", error);
            }
        });
    }
    for (auto& w : workers) w.join();
    // Consume any retained prefetch so none of the quota remains owned.
    std::vector<std::uint8_t> bytes;
    coordinator.take_prefetched("track-b", bytes, error);
    coordinator.take_prefetched("track-c", bytes, error);
    if (quota.contains("prefetch:track-b")) quota.release("prefetch:track-b");
    if (quota.contains("prefetch:track-c")) quota.release("prefetch:track-c");
    EXPECT_EQ(quota.used_bytes(), 0u);
    EXPECT_EQ(quota.allocation_count(), 0u);
    EXPECT_LE(coordinator.stale_release_count() + coordinator.discarded_fetch_count(),
              coordinator.events().size());
}

} // namespace
} // namespace falcon
