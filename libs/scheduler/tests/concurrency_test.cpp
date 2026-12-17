#include <falcon/scheduler/scheduler.hpp>

#include <atomic>
#include <chrono>
#include <future>
#include <vector>

#include <gtest/gtest.h>

TEST(SchedulerConcurrency, WorkerCountBoundsActiveWorkAndRecoversAfterFailure) {
    constexpr int worker_limit = 2;
    falcon::scheduler::Scheduler scheduler(worker_limit);
    std::atomic<int> active{0};
    std::atomic<int> peak{0};
    std::atomic<int> completed{0};
    std::promise<void> release;
    auto gate = release.get_future().share();
    std::promise<void> both_started;
    auto started = both_started.get_future();
    std::promise<void> all_finished;
    auto finished = all_finished.get_future();
    std::atomic<bool> signalled{false};
    std::atomic<int> finished_count{0};
    auto mark_finished = [&] {
        if (++finished_count == 8) all_finished.set_value();
    };
    for (int i = 0; i < 8; ++i) {
        ASSERT_TRUE(scheduler.submit([&, i] {
            const int now = ++active;
            int old = peak.load();
            while (old < now && !peak.compare_exchange_weak(old, now)) {}
            if (now == worker_limit && !signalled.exchange(true)) both_started.set_value();
            gate.wait();
            --active;
            if (i == 0) {
                mark_finished();
                throw std::runtime_error("isolated work failure");
            }
            ++completed;
            mark_finished();
        }));
    }
    ASSERT_EQ(started.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    EXPECT_EQ(peak.load(), worker_limit);
    release.set_value();
    ASSERT_EQ(finished.wait_for(std::chrono::seconds(2)), std::future_status::ready);
    scheduler.shutdown();
    EXPECT_EQ(active.load(), 0);
    EXPECT_EQ(peak.load(), worker_limit);
    EXPECT_EQ(completed.load(), 7);
}
