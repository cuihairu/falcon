/**
 * @file seek_prefetch_coordinator_test.cpp
 * @brief MED-011 consecutive seek and late-callback guard tests
 */

#include <falcon/media/seek_prefetch_coordinator.hpp>

#include <gtest/gtest.h>

#include <thread>
#include <vector>

namespace falcon::media {
namespace {

TEST(MediaSeekPrefetchTest, ConsecutiveSeeksCancelOlderPrefetchAndDropLateCallback) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 4096);
    const auto first = coordinator.seek(0);
    ASSERT_TRUE(first.accepted);
    EXPECT_EQ(first.generation, 1u);
    const auto ticket = coordinator.issue_prefetch(0, 1024);
    ASSERT_TRUE(ticket.valid);
    EXPECT_EQ(coordinator.active_prefetch_count(), 1u);

    const auto second = coordinator.seek(8192);
    EXPECT_TRUE(second.accepted);
    EXPECT_EQ(second.generation, 2u);
    EXPECT_EQ(second.cancelled_prefetches, 1u);
    EXPECT_EQ(second.window.start_offset, 8192u);
    EXPECT_EQ(coordinator.active_prefetch_count(), 0u);

    const auto late = coordinator.complete_prefetch(ticket, 1024);
    EXPECT_FALSE(late.accepted);
    EXPECT_EQ(late.drop_reason, PrefetchDropReason::StaleGeneration);
    EXPECT_EQ(coordinator.late_callback_drops(), 1u);
    EXPECT_EQ(coordinator.accepted_deliveries(), 0u);
}

TEST(MediaSeekPrefetchTest, CurrentGenerationOutsideWindowCallbackIsDropped) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 4096);
    ASSERT_TRUE(coordinator.seek(0).accepted);
    // Fabricate an in-generation ticket whose offset lies outside the window.
    PrefetchTicket stale_offset;
    stale_offset.valid = true;
    stale_offset.generation = coordinator.current_generation();
    stale_offset.offset = 8192;
    stale_offset.length = 128;
    const auto completion = coordinator.complete_prefetch(stale_offset, 128);
    EXPECT_FALSE(completion.accepted);
    EXPECT_EQ(completion.drop_reason, PrefetchDropReason::OutsideWindow);
    EXPECT_EQ(coordinator.late_callback_drops(), 1u);
}

TEST(MediaSeekPrefetchTest, InWindowCurrentGenerationCallbacksAcceptedOnce) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 4096);
    ASSERT_TRUE(coordinator.seek(512).accepted);
    const auto t0 = coordinator.issue_prefetch(512, 256);
    const auto t1 = coordinator.issue_prefetch(768, 256);
    ASSERT_TRUE(t0.valid);
    ASSERT_TRUE(t1.valid);
    EXPECT_EQ(coordinator.active_prefetch_count(), 2u);

    EXPECT_FALSE(coordinator.issue_prefetch(512, 256).valid);  // duplicate
    EXPECT_FALSE(coordinator.issue_prefetch(8192, 256).valid); // outside window
    EXPECT_FALSE(coordinator.issue_prefetch(768, 0).valid);    // zero length

    EXPECT_TRUE(coordinator.complete_prefetch(t1, 256).accepted);
    EXPECT_TRUE(coordinator.complete_prefetch(t0, 256).accepted);
    EXPECT_FALSE(coordinator.complete_prefetch(t0, 256).accepted);  // duplicate callback
    EXPECT_EQ(coordinator.accepted_deliveries(), 2u);
    EXPECT_EQ(coordinator.late_callback_drops(), 1u);
    EXPECT_EQ(coordinator.active_prefetch_count(), 0u);
}

TEST(MediaSeekPrefetchTest, CancelAllInvalidatesOutstandingTickets) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 4096);
    ASSERT_TRUE(coordinator.seek(0).accepted);
    const auto ticket = coordinator.issue_prefetch(0, 512);
    ASSERT_TRUE(ticket.valid);
    EXPECT_EQ(coordinator.cancel_all("stop"), 1u);
    EXPECT_EQ(coordinator.cancel_reason(), "stop");
    const auto gen_before = coordinator.current_generation();
    EXPECT_EQ(coordinator.complete_prefetch(ticket, 512).drop_reason,
              PrefetchDropReason::StaleGeneration);
    EXPECT_FALSE(coordinator.issue_prefetch(0, 128).valid);
    // A fresh seek after cancel_all starts a new generation.
    EXPECT_TRUE(coordinator.seek(0).accepted);
    EXPECT_EQ(coordinator.current_generation(), gen_before + 1);
    EXPECT_TRUE(coordinator.issue_prefetch(0, 128).valid);
}

TEST(MediaSeekPrefetchTest, SeekToSameOffsetIsIdempotent) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 4096);
    const auto first = coordinator.seek(1024);
    const auto ticket = coordinator.issue_prefetch(1024, 128);
    ASSERT_TRUE(ticket.valid);
    const auto same = coordinator.seek(1024);
    EXPECT_TRUE(same.accepted);
    EXPECT_EQ(same.generation, first.generation);
    EXPECT_EQ(same.cancelled_prefetches, 0u);
    EXPECT_EQ(coordinator.active_prefetch_count(), 1u);
    EXPECT_TRUE(coordinator.complete_prefetch(ticket, 128).accepted);
    EXPECT_EQ(coordinator.seek_count(), 1u);
}

TEST(MediaSeekPrefetchTest, RapidSeeksAcceptOnlyLastGeneration) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 8192);
    std::vector<PrefetchTicket> tickets;
    for (std::uint64_t i = 0; i < 50; ++i) {
        const auto plan = coordinator.seek(i * 1024);
        ASSERT_TRUE(plan.accepted);
        EXPECT_EQ(plan.generation, i + 1);
        const auto ticket =
            coordinator.issue_prefetch(plan.target_offset, 256);
        ASSERT_TRUE(ticket.valid);
        tickets.push_back(ticket);
    }
    EXPECT_EQ(coordinator.seek_count(), 50u);
    EXPECT_EQ(coordinator.cancelled_prefetch_count(), 49u);
    for (std::size_t i = 0; i + 1 < tickets.size(); ++i) {
        EXPECT_FALSE(coordinator.complete_prefetch(tickets[i], 256).accepted);
    }
    EXPECT_EQ(coordinator.late_callback_drops(), 49u);
    EXPECT_TRUE(coordinator.complete_prefetch(tickets.back(), 256).accepted);
    EXPECT_EQ(coordinator.accepted_deliveries(), 1u);
}

TEST(MediaSeekPrefetchTest, SeekBeyondTotalSizeIsRejected) {
    SeekPrefetchCoordinator coordinator(4096, 1024);
    const auto plan = coordinator.seek(4097);
    EXPECT_FALSE(plan.accepted);
    EXPECT_EQ(coordinator.current_generation(), 0u);
    const auto exact = coordinator.seek(4096);
    EXPECT_TRUE(exact.accepted);
    EXPECT_EQ(exact.window.end_offset, 4096u);
}

TEST(MediaSeekPrefetchTest, ConcurrentLateCallbacksNeverMisdeliver) {
    SeekPrefetchCoordinator coordinator(1024 * 1024, 4096);
    const auto first = coordinator.seek(0);
    std::vector<PrefetchTicket> tickets;
    for (std::uint64_t off = 0; off < 2048; off += 256) {
        const auto t = coordinator.issue_prefetch(off, 256);
        ASSERT_TRUE(t.valid);
        tickets.push_back(t);
    }
    // Advance the generation before launching the workers so every callback
    // is guaranteed to be a late callback from the stale generation.
    const auto second = coordinator.seek(4096);
    std::vector<std::thread> workers;
    for (const auto& ticket : tickets) {
        workers.emplace_back([&coordinator, ticket]() {
            for (int i = 0; i < 20; ++i) {
                coordinator.complete_prefetch(ticket, 256);
            }
        });
    }
    for (auto& w : workers) {
        w.join();
    }
    EXPECT_EQ(second.generation, 2u);
    EXPECT_EQ(coordinator.accepted_deliveries(), 0u);
    EXPECT_EQ(coordinator.late_callback_drops(), tickets.size() * 20);
}

} // namespace
} // namespace falcon::media
