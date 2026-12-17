#include <falcon/scheduler/scheduler.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(SchedulerShutdown, CancelsActiveAndQueuedWorkThenRejectsSubmission) {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> started_promise;
    auto started = started_promise.get_future();
    std::atomic<int> queued_calls{0};
    ASSERT_TRUE(scheduler.submit_cancellable([&](const auto& token) {
        started_promise.set_value();
        while (!token.stop_requested()) std::this_thread::yield();
    }).valid());
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    auto queued = scheduler.submit_cancellable([&](const auto&) { ++queued_calls; });
    ASSERT_TRUE(queued.valid());
    scheduler.shutdown();
    EXPECT_EQ(queued_calls.load(), 0);
    EXPECT_FALSE(scheduler.submit([] {}));
    EXPECT_FALSE(scheduler.submit_cancellable([](const auto&) {}).valid());
}

