#include <falcon/scheduler/scheduler.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <thread>

#include <gtest/gtest.h>

using namespace std::chrono_literals;

TEST(SchedulerCancellation, QueuedWorkDoesNotExecuteAfterCancellation) {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> release;
    auto gate = release.get_future().share();
    ASSERT_TRUE(scheduler.submit([&] { gate.wait(); }));
    std::atomic<int> calls{0};
    auto queued = scheduler.submit_cancellable([&](const auto&) { ++calls; });
    EXPECT_TRUE(queued.cancel());
    EXPECT_FALSE(queued.cancel());
    release.set_value();
    scheduler.shutdown();
    EXPECT_EQ(calls.load(), 0);
}

TEST(SchedulerCancellation, RunningWorkReceivesCancellationOnceAndSlotRecovers) {
    falcon::scheduler::Scheduler scheduler(1);
    std::promise<void> started_promise;
    auto started = started_promise.get_future();
    std::promise<void> observed_promise;
    auto observed = observed_promise.get_future();
    std::atomic<int> cancellation_observations{0};
    auto running = scheduler.submit_cancellable([&](const auto& token) {
        started_promise.set_value();
        while (!token.stop_requested()) std::this_thread::yield();
        ++cancellation_observations;
        observed_promise.set_value();
    });
    ASSERT_EQ(started.wait_for(2s), std::future_status::ready);
    EXPECT_TRUE(running.cancel());
    EXPECT_FALSE(running.cancel());
    ASSERT_EQ(observed.wait_for(2s), std::future_status::ready);
    std::promise<void> next;
    auto next_future = next.get_future();
    ASSERT_TRUE(scheduler.submit([&] { next.set_value(); }));
    EXPECT_EQ(next_future.wait_for(2s), std::future_status::ready);
    scheduler.shutdown();
    EXPECT_EQ(cancellation_observations.load(), 1);
}
