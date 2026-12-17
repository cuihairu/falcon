#include <falcon/scheduler/scheduler.hpp>

#include <atomic>
#include <chrono>
#include <future>

#include <gtest/gtest.h>

TEST(SchedulerConsumer, ExecutesSubmittedWorkExactlyOnce) {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> completed;
    std::atomic<int> calls{0};
    auto future = completed.get_future();
    ASSERT_TRUE(scheduler.submit([&] {
        if (++calls == 1) completed.set_value();
    }));
    ASSERT_EQ(future.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    scheduler.shutdown();
    EXPECT_EQ(calls.load(), 1);
    EXPECT_FALSE(scheduler.submit([] {}));
}

