#include <falcon/pending_write_budget.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <atomic>
#include <future>
#include <thread>

using namespace std::chrono_literals;

TEST(PendingWriteBudgetTest, BlocksAtLimitAndResumesOnlyAtLowWatermark)
{
    falcon::PendingWriteBudget budget(100, 60);
    auto first = budget.reserve(60, 10ms);
    auto second_piece = budget.reserve(5, 10ms);
    auto third_piece = budget.reserve(5, 10ms);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second_piece);
    ASSERT_TRUE(third_piece);
    auto waiting = std::async(std::launch::async, [&] {
        return budget.reserve(40, 2s);
    });
    const auto deadline = std::chrono::steady_clock::now() + 200ms;
    while (!budget.reads_paused() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::yield();
    ASSERT_TRUE(budget.reads_paused());

    second_piece->reset();
    EXPECT_TRUE(budget.reads_paused()); // 65 bytes is still above low water
    EXPECT_EQ(waiting.wait_for(20ms), std::future_status::timeout);
    third_piece->reset(); // reaching 60 bytes reopens producer admission
    ASSERT_EQ(waiting.wait_for(200ms), std::future_status::ready);
    auto second = waiting.get();
    ASSERT_TRUE(second);
    EXPECT_EQ(budget.used_bytes(), 100u);
    EXPECT_LE(budget.peak_bytes(), 100u);
}

TEST(PendingWriteBudgetTest, OversizedCancelledAndTimedOutRequestsUseNoBytes)
{
    falcon::PendingWriteBudget budget(16, 8);
    EXPECT_FALSE(budget.reserve(17, 10ms));
    std::atomic<bool> cancelled{true};
    EXPECT_FALSE(budget.reserve(4, 1s, [&] { return cancelled.load(); }));
    EXPECT_FALSE(budget.reserve(4, 0ms));
    EXPECT_EQ(budget.used_bytes(), 0u);
    EXPECT_EQ(budget.peak_bytes(), 0u);
}

TEST(PendingWriteBudgetTest, ReservationMoveAssignmentAndInvalidLimits)
{
    EXPECT_THROW(falcon::PendingWriteBudget(0, 0), std::invalid_argument);
    EXPECT_THROW(falcon::PendingWriteBudget(16, 16), std::invalid_argument);

    falcon::PendingWriteBudget budget(100, 40);
    auto first = budget.reserve(60, 10ms);
    auto second = budget.reserve(40, 10ms);
    ASSERT_TRUE(first);
    ASSERT_TRUE(second);
    EXPECT_TRUE(static_cast<bool>(*first));
    EXPECT_EQ(budget.used_bytes(), 100u);
    EXPECT_TRUE(budget.reads_paused());

    *first = std::move(*second);
    EXPECT_FALSE(static_cast<bool>(*second));
    EXPECT_EQ(budget.used_bytes(), 40u);
    EXPECT_FALSE(budget.reads_paused());
    first->reset();
    EXPECT_EQ(budget.used_bytes(), 0u);
}
