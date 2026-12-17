#include <falcon/scheduler/scheduler.hpp>

#include <future>
#include <mutex>
#include <vector>

#include <gtest/gtest.h>

TEST(SchedulerPriority, OrdersPriorityAndPreservesFifoWithinPriority) {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> gate;
    auto release = gate.get_future().share();
    std::mutex mutex;
    std::vector<int> order;
    ASSERT_TRUE(scheduler.submit([&] { release.wait(); }));
    ASSERT_TRUE(scheduler.submit([&] { std::lock_guard lock(mutex); order.push_back(1); },
                                 falcon::scheduler::Scheduler::Priority::Normal));
    ASSERT_TRUE(scheduler.submit([&] { std::lock_guard lock(mutex); order.push_back(2); },
                                 falcon::scheduler::Scheduler::Priority::Normal));
    ASSERT_TRUE(scheduler.submit([&] { std::lock_guard lock(mutex); order.push_back(3); },
                                 falcon::scheduler::Scheduler::Priority::High));
    gate.set_value();
    scheduler.shutdown();
    EXPECT_EQ(order, (std::vector<int>{3, 1, 2}));
}
