#include <falcon/scheduler/scheduler.hpp>

#include <atomic>
#include <chrono>
#include <future>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(SchedulerRetry, DelaysExecutionAndCanBeCancelledBeforeDeadline) {
    falcon::scheduler::Scheduler scheduler(1);
    std::atomic<int> calls{0};
    std::promise<void> completed;
    auto future = completed.get_future();
    auto delayed = scheduler.submit_after(150ms, [&](const auto&) {
        ++calls;
        completed.set_value();
    });
    ASSERT_TRUE(delayed.valid());
    EXPECT_EQ(future.wait_for(30ms), std::future_status::timeout);
    EXPECT_TRUE(delayed.cancel());

    auto second = scheduler.submit_after(80ms, [&](const auto&) {
        ++calls;
        completed.set_value();
    });
    ASSERT_TRUE(second.valid());
    ASSERT_EQ(future.wait_for(2s), std::future_status::ready);
    scheduler.shutdown();
    EXPECT_EQ(calls.load(), 1);
}
