#include <gtest/gtest.h>

#include <falcon/thread_watchdog.hpp>

#include <chrono>
#include <string>
#include <vector>

using namespace std::chrono_literals;

namespace {

std::vector<std::string> sample_frames(std::uint64_t) {
    return {"falcon!MainWindow::paint", "falcon!ThemeManager::apply_stylesheet"};
}

void suspend_for(std::chrono::milliseconds duration) {
    std::this_thread::sleep_for(duration);
}

// Poll until cond() is true or the budget runs out. The monitor thread
// samples every 10 ms and pushes the event only after the sampler returns;
// a loaded CI machine (macOS runner, parallel ctest) can stretch that past
// the nominal sleep window, so tests must wait for the event instead of
// assuming it landed before the next heartbeat.
template <typename Predicate>
bool wait_until(Predicate&& cond, std::chrono::milliseconds budget) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (!cond()) {
        if (std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    return true;
}

}  // namespace

TEST(ThreadWatchdogTest, SamplesStallAndClosesDurationOnRecovery) {
    falcon::ThreadWatchdog watchdog(80ms, 0ms, sample_frames);
    watchdog.start(42);
    ASSERT_TRUE(watchdog.running());

    suspend_for(140ms);
    watchdog.heartbeat();
    auto events = watchdog.take_events();

    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(events[0].stack_sampled);
    ASSERT_EQ(events[0].stack_frames.size(), 2u);
    EXPECT_EQ(events[0].stack_frames[0], "falcon!MainWindow::paint");
    EXPECT_GE(events[0].duration, 80ms);
    watchdog.stop();
    EXPECT_FALSE(watchdog.running());
}

TEST(ThreadWatchdogTest, CooldownSuppressesConsecutiveStalls) {
    falcon::ThreadWatchdog watchdog(40ms, 300ms, sample_frames);
    watchdog.start(7);

    suspend_for(80ms);
    watchdog.heartbeat();
    suspend_for(80ms);
    watchdog.heartbeat();
    // Capture the drained event: waiting must not leave the queue empty for
    // the cooldown assertion below.
    std::vector<falcon::ThreadWatchdogEvent> first;
    ASSERT_TRUE(wait_until(
        [&] { first = watchdog.take_events(); return !first.empty(); },
        1000ms));

    // A second stall inside the cooldown window is suppressed, so no further
    // event arrives until the cooldown has elapsed.
    suspend_for(80ms);
    watchdog.heartbeat();
    EXPECT_TRUE(watchdog.take_events().empty());

    // A gap past the suspend threshold resets the baseline instead of
    // reporting a fake stall, so the event list stays empty as well.
    suspend_for(500ms);
    watchdog.heartbeat();
    EXPECT_TRUE(watchdog.take_events().empty());
    watchdog.stop();
}

TEST(ThreadWatchdogTest, ResetBaselineIgnoresSleepWakeGap) {
    falcon::ThreadWatchdog watchdog(40ms, 0ms, sample_frames);
    watchdog.start(9);

    // A suspended machine has no heartbeat for longer than 4x threshold.
    // The OS notifies the watchdog on wake before the next heartbeat.
    suspend_for(250ms);
    watchdog.reset_baseline();
    watchdog.heartbeat();
    EXPECT_TRUE(watchdog.take_events().empty());
    watchdog.stop();
}

TEST(ThreadWatchdogTest, ResetBaselineDropsPendingStallEvent) {
    falcon::ThreadWatchdog watchdog(40ms, 0ms, sample_frames);
    watchdog.start(11);

    suspend_for(80ms);
    std::vector<falcon::ThreadWatchdogEvent> pending;
    for (int i = 0; i < 50 && pending.empty(); ++i) {
        pending = watchdog.take_events();
        if (pending.empty()) suspend_for(10ms);
    }
    ASSERT_FALSE(pending.empty());

    watchdog.reset_baseline();
    watchdog.heartbeat();
    EXPECT_TRUE(watchdog.take_events().empty());
    watchdog.stop();
}

TEST(ThemeSwitchTimerTest, RecordsPaletteAndStylesheetStages) {
    falcon::ThemeSwitchTimer timer;
    timer.begin();
    suspend_for(20ms);
    timer.mark_palette_done();
    suspend_for(20ms);
    timer.mark_stylesheet_done();
    suspend_for(5ms);

    const auto timing = timer.finish();
    ASSERT_TRUE(timing.has_value());
    EXPECT_GE(timing->palette, 15ms);
    EXPECT_GE(timing->stylesheet, 15ms);
    EXPECT_GE(timing->total, 40ms);
}
