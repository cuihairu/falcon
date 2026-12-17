#include <falcon/data_flow_budget.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

using namespace std::chrono_literals;

TEST(DataFlowBudgetTest, EnforcesGlobalTaskAndHostLimitsAndReturnsLeases)
{
    falcon::DataFlowBudget budget(2, 1, 2);
    auto first = budget.acquire("task-a", "host-a", 10ms);
    ASSERT_TRUE(first);
    EXPECT_EQ(budget.active(), 1u);
    EXPECT_EQ(budget.active_for_task("task-a"), 1u);

    EXPECT_FALSE(budget.acquire("task-a", "host-b", 5ms));
    auto second = budget.acquire("task-b", "host-a", 10ms);
    ASSERT_TRUE(second);
    EXPECT_EQ(budget.active_for_host("host-a"), 2u);
    EXPECT_FALSE(budget.acquire("task-c", "host-b", 5ms)); // global cap

    first->reset();
    EXPECT_EQ(budget.active(), 1u);
    auto third = budget.acquire("task-c", "host-b", 10ms);
    ASSERT_TRUE(third);
    EXPECT_EQ(budget.active(), 2u);
}

TEST(DataFlowBudgetTest, CancellationAndTimeoutDoNotLeakSlots)
{
    falcon::DataFlowBudget budget(1, 1, 1);
    auto held = budget.acquire("task-a", "host-a", 10ms);
    ASSERT_TRUE(held);

    std::atomic<bool> cancelled{false};
    auto waiting = std::async(std::launch::async, [&] {
        return budget.acquire("task-b", "host-b", 2s,
                              [&] { return cancelled.load(); });
    });
    std::this_thread::sleep_for(30ms);
    cancelled.store(true);
    EXPECT_FALSE(waiting.get());
    EXPECT_EQ(budget.active(), 1u);

    held.reset();
    auto next = budget.acquire("task-b", "host-b", 10ms);
    ASSERT_TRUE(next);
    next.reset();
    EXPECT_EQ(budget.active(), 0u);
}

TEST(DataFlowBudgetTest, InvalidKeysAreRejected)
{
    falcon::DataFlowBudget budget(1, 1, 1);
    EXPECT_FALSE(budget.acquire("", "host", 1ms));
    EXPECT_FALSE(budget.acquire("task", "", 1ms));
}
