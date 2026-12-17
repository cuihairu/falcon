#include <falcon/scheduler/scheduler.hpp>

#include <future>
#include <mutex>
#include <vector>

#include <gtest/gtest.h>

TEST(SchedulerPriority, OrdersPriorityAndPreservesFifoWithinPriority) {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> gate;
    auto release = gate.get_future().share();
    std::promise<void> blocker_started;
    auto blocker = blocker_started.get_future();
    std::promise<void> all_ordered;
    auto ordered = all_ordered.get_future();
    std::mutex mutex;
    std::vector<int> order;
    auto record = [&](int value) {
        bool done;
        {
            std::lock_guard lock(mutex);
            order.push_back(value);
            done = order.size() == 3;
        }
        if (done) all_ordered.set_value();
    };
    ASSERT_TRUE(scheduler.submit([&] {
        blocker_started.set_value();
        release.wait();
    }, falcon::scheduler::Scheduler::Priority::Critical));
    ASSERT_EQ(blocker.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    ASSERT_TRUE(scheduler.submit([&] { record(1); },
                                 falcon::scheduler::Scheduler::Priority::Normal));
    ASSERT_TRUE(scheduler.submit([&] { record(2); },
                                 falcon::scheduler::Scheduler::Priority::Normal));
    ASSERT_TRUE(scheduler.submit([&] { record(3); },
                                 falcon::scheduler::Scheduler::Priority::High));
    gate.set_value();
    ASSERT_EQ(ordered.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    scheduler.shutdown();
    EXPECT_EQ(order, (std::vector<int>{3, 1, 2}));
}
