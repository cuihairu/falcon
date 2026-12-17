#include <falcon/data_flow_budget.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>
#include <vector>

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

TEST(DataFlowBudgetTest, WeightedWaitersUseAvailableCapacityWithoutStarvingOthers)
{
    falcon::DataFlowBudget budget(1, 1, 4);
    auto blocker = budget.acquire("blocker", "host", 10ms);
    ASSERT_TRUE(blocker);
    auto normal = std::async(std::launch::async, [&] {
        return budget.acquire("normal", "host", 2s, {}, 1);
    });
    auto high = std::async(std::launch::async, [&] {
        return budget.acquire("high", "host", 2s, {}, 2);
    });
    const auto queued_deadline = std::chrono::steady_clock::now() + 200ms;
    while (budget.waiting() != 2 && std::chrono::steady_clock::now() < queued_deadline)
        std::this_thread::yield();
    ASSERT_EQ(budget.waiting(), 2u);
    blocker.reset();

    ASSERT_EQ(high.wait_for(200ms), std::future_status::ready);
    auto high_lease = high.get();
    ASSERT_TRUE(high_lease);
    EXPECT_EQ(normal.wait_for(10ms), std::future_status::timeout);
    high_lease.reset();
    ASSERT_EQ(normal.wait_for(200ms), std::future_status::ready);
    auto normal_lease = normal.get();
    ASSERT_TRUE(normal_lease);
    normal_lease.reset();
}

TEST(DataFlowBudgetTest, IdleCapacityCanBeBorrowedByOneTask)
{
    falcon::DataFlowBudget budget(4, 4, 4);
    std::vector<falcon::DataFlowBudget::Lease> leases;
    for (int i = 0; i < 4; ++i) {
        auto lease = budget.acquire("active-task", "origin", 10ms);
        ASSERT_TRUE(lease);
        leases.push_back(std::move(*lease));
    }
    EXPECT_EQ(budget.active_for_task("active-task"), 4u);
}
