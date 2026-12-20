#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace falcon {

/// One sampled main-thread stall. `duration` is measured from the last
/// heartbeat before the stall to the heartbeat that observed recovery.
struct ThreadWatchdogEvent {
    std::chrono::steady_clock::time_point started_at{};
    std::chrono::milliseconds duration{0};
    bool stack_sampled = false;
    std::vector<std::string> stack_frames;
    std::string note;
};

/// Collect a stack for a native thread id. Tests inject a deterministic
/// sampler; production uses the platform implementation (Windows StackWalk64,
/// best-effort empty elsewhere).
using ThreadStackSampler = std::function<std::vector<std::string>(std::uint64_t)>;

std::vector<std::string> default_thread_stack_sampler(std::uint64_t native_thread_id);

/// Off-thread main-loop monitor. It never blocks the monitored thread: the
/// application calls heartbeat() from its main loop, while a worker thread
/// samples a stall once threshold is crossed and enforces a cooldown between
/// consecutive events.
class ThreadWatchdog final {
public:
    ThreadWatchdog(std::chrono::milliseconds threshold,
                   std::chrono::milliseconds cooldown,
                   ThreadStackSampler sampler = {});
    ~ThreadWatchdog();

    ThreadWatchdog(const ThreadWatchdog&) = delete;
    ThreadWatchdog& operator=(const ThreadWatchdog&) = delete;

    void start(std::uint64_t native_thread_id);
    void stop();
    bool running() const;

    /// Call from the monitored main loop. Closes an active stall event.
    void heartbeat();

    /// Reset the baseline without emitting an event (sleep/wake, debugger).
    void reset_baseline();

    std::vector<ThreadWatchdogEvent> take_events();

private:
    void monitor_loop();
    bool should_report(std::chrono::steady_clock::time_point now);

    std::chrono::milliseconds threshold_;
    std::chrono::milliseconds cooldown_;
    ThreadStackSampler sampler_;

    mutable std::mutex mutex_;
    bool running_ = false;
    bool stalled_ = false;
    std::uint64_t generation_ = 0;
    std::uint64_t native_thread_id_ = 0;
    std::chrono::steady_clock::time_point last_heartbeat_{};
    std::chrono::steady_clock::time_point last_event_at_{};
    std::vector<ThreadWatchdogEvent> events_;
    std::thread worker_;
};

/// Stage timings for one theme switch. The QSS stage is measured from the
/// palette stage, so a slow palette does not inflate the stylesheet number.
struct ThemeSwitchTiming {
    std::chrono::milliseconds palette{0};
    std::chrono::milliseconds stylesheet{0};
    std::chrono::milliseconds total{0};
};

class ThemeSwitchTimer final {
public:
    void begin();
    void mark_palette_done();
    void mark_stylesheet_done();
    std::optional<ThemeSwitchTiming> finish();

private:
    std::chrono::steady_clock::time_point start_{};
    std::optional<std::chrono::steady_clock::time_point> palette_done_;
    std::optional<std::chrono::steady_clock::time_point> stylesheet_done_;
};

}  // namespace falcon
