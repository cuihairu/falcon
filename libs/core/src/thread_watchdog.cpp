#include <falcon/thread_watchdog.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <mutex>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#endif

namespace falcon {
namespace {

using Clock = std::chrono::steady_clock;

std::int64_t ms_between(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(to - from).count();
}

// A gap much larger than the stall threshold indicates a suspend/resume or
// process starvation rather than a UI stall. Give the monitor thread enough
// slack to be scheduled on loaded CI runners before discarding the gap.
constexpr int kSuspendGapThresholdFactor = 8;

}  // namespace

std::vector<std::string> default_thread_stack_sampler(std::uint64_t native_thread_id) {
#ifdef _WIN32
    HANDLE thread = ::OpenThread(
        THREAD_GET_CONTEXT | THREAD_SUSPEND_RESUME | THREAD_QUERY_INFORMATION,
        FALSE, static_cast<DWORD>(native_thread_id));
    if (!thread) return {};

    static std::once_flag symbols_once;
    std::call_once(symbols_once, [] {
        ::SymSetOptions(SYMOPT_DEFERRED_LOADS | SYMOPT_LOAD_LINES);
        ::SymInitialize(::GetCurrentProcess(), nullptr, TRUE);
    });

    std::vector<std::string> frames;
    if (::SuspendThread(thread) == static_cast<DWORD>(-1)) {
        ::CloseHandle(thread);
        return {};
    }

    CONTEXT context{};
    context.ContextFlags = CONTEXT_FULL;
    if (::GetThreadContext(thread, &context)) {
        STACKFRAME64 frame{};
        frame.AddrPC.Mode = AddrModeFlat;
        frame.AddrStack.Mode = AddrModeFlat;
        frame.AddrFrame.Mode = AddrModeFlat;
#if defined(_M_X64)
        DWORD machine = IMAGE_FILE_MACHINE_AMD64;
        frame.AddrPC.Offset = context.Rip;
        frame.AddrStack.Offset = context.Rsp;
        frame.AddrFrame.Offset = context.Rbp;
#elif defined(_M_IX86)
        DWORD machine = IMAGE_FILE_MACHINE_I386;
        frame.AddrPC.Offset = context.Eip;
        frame.AddrStack.Offset = context.Esp;
        frame.AddrFrame.Offset = context.Ebp;
#else
        DWORD machine = 0;
#endif
        if (machine != 0) {
            while (frames.size() < 32 && ::StackWalk64(
                       machine, ::GetCurrentProcess(), thread, &frame, &context,
                       nullptr, nullptr, nullptr, nullptr)) {
                std::vector<unsigned char> symbol_buffer(
                    sizeof(SYMBOL_INFO) + 256, 0);
                auto* symbol = reinterpret_cast<PSYMBOL_INFO>(symbol_buffer.data());
                symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
                symbol->MaxNameLen = 255;
                DWORD64 displacement = 0;
                std::string name = "unknown";
                if (::SymFromAddr(::GetCurrentProcess(), frame.AddrPC.Offset,
                                  &displacement, symbol)) {
                    name.assign(symbol->Name, symbol->NameLen);
                }
                IMAGEHLP_LINE64 line{};
                line.SizeOfStruct = sizeof(IMAGEHLP_LINE64);
                DWORD line_displacement = 0;
                std::string location;
                if (::SymGetLineFromAddr64(::GetCurrentProcess(), frame.AddrPC.Offset,
                                           &line_displacement, &line)) {
                    location = std::string(line.FileName) + ":" +
                               std::to_string(line.LineNumber);
                } else {
                    location = "0x" + std::to_string(frame.AddrPC.Offset);
                }
                frames.push_back(name + " " + location);
            }
        }
    }

    ::ResumeThread(thread);
    ::CloseHandle(thread);
    return frames;
#else
    (void)native_thread_id;
    return {};
#endif
}

ThreadWatchdog::ThreadWatchdog(std::chrono::milliseconds threshold,
                               std::chrono::milliseconds cooldown,
                               ThreadStackSampler sampler)
    : threshold_(std::max<std::chrono::milliseconds>(threshold,
                                                     std::chrono::milliseconds{1})),
      cooldown_(std::max<std::chrono::milliseconds>(cooldown, std::chrono::milliseconds{0})),
      sampler_(std::move(sampler)) {
    if (!sampler_) sampler_ = default_thread_stack_sampler;
}

ThreadWatchdog::~ThreadWatchdog() {
    stop();
}

void ThreadWatchdog::start(std::uint64_t native_thread_id) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (running_) return;
    const auto now = Clock::now();
    running_ = true;
    stalled_ = false;
    ++generation_;
    native_thread_id_ = native_thread_id;
    last_heartbeat_ = now;
    last_event_at_ = Clock::time_point{};
    events_.clear();
    worker_ = std::thread([this] { monitor_loop(); });
}

void ThreadWatchdog::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!running_) return;
        running_ = false;
        ++generation_;
    }
    if (worker_.joinable()) worker_.join();
}

bool ThreadWatchdog::running() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return running_;
}

bool ThreadWatchdog::should_report(Clock::time_point now) {
    if (!running_) return false;
    const auto elapsed = now - last_heartbeat_;
    if (elapsed < threshold_) return false;
    // A suspend/resume or debugger pause produces a huge monotonic gap. Reset
    // instead of reporting a fake UI stall.
    if (elapsed > threshold_ * kSuspendGapThresholdFactor) {
        // A suspend gap may have been sampled before it grew past the gap
        // threshold. Discard that pending event instead of reporting it later.
        if (stalled_ && !events_.empty()) events_.pop_back();
        last_heartbeat_ = now;
        stalled_ = false;
        // Restart the cooldown for this observed suspend window. Without it a
        // report can land in the (threshold, gap threshold] tail of the same
        // gap — after this reset but before the next one — and survive until
        // the next heartbeat, misreporting the sleep as a UI stall.
        last_event_at_ = now;
        return false;
    }
    if (now - last_event_at_ < cooldown_) return false;
    if (stalled_) return false;
    last_event_at_ = now;
    stalled_ = true;
    return true;
}

void ThreadWatchdog::monitor_loop() {
    for (;;) {
        std::uint64_t thread_id = 0;
        std::uint64_t generation = 0;
        Clock::time_point started_at{};
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_) return;
            if (should_report(Clock::now())) {
                thread_id = native_thread_id_;
                generation = generation_;
                started_at = last_heartbeat_;
            }
        }
        if (thread_id != 0 || started_at != Clock::time_point{}) {
            auto frames = sampler_(thread_id);
            ThreadWatchdogEvent event;
            event.started_at = started_at;
            event.duration = std::chrono::duration_cast<std::chrono::milliseconds>(
                Clock::now() - started_at);
            event.stack_sampled = !frames.empty();
            event.stack_frames = std::move(frames);
            event.note = event.stack_sampled ? "sampled" : "stack-sampler-unavailable";
            std::lock_guard<std::mutex> lock(mutex_);
            // A reset_baseline() may arrive while the sampler is running.
            // Do not publish a sample from the abandoned generation.
            if (running_ && generation == generation_) {
                events_.push_back(std::move(event));
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

void ThreadWatchdog::heartbeat() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!running_) return;
    const auto now = Clock::now();
    if (stalled_ && !events_.empty()) {
        events_.back().duration = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - events_.back().started_at);
    }
    stalled_ = false;
    last_heartbeat_ = now;
}

void ThreadWatchdog::reset_baseline() {
    std::lock_guard<std::mutex> lock(mutex_);
    // The monitor may already have emitted the stall before the OS delivers
    // the sleep/wake notification. Drop that pending event instead of
    // reporting a suspend gap as a UI freeze.
    if (stalled_ && !events_.empty()) events_.pop_back();
    last_heartbeat_ = Clock::now();
    stalled_ = false;
    ++generation_;
}

std::vector<ThreadWatchdogEvent> ThreadWatchdog::take_events() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ThreadWatchdogEvent> taken;
    taken.swap(events_);
    return taken;
}

void ThemeSwitchTimer::begin() {
    start_ = Clock::now();
    palette_done_.reset();
    stylesheet_done_.reset();
}

void ThemeSwitchTimer::mark_palette_done() {
    palette_done_ = Clock::now();
}

void ThemeSwitchTimer::mark_stylesheet_done() {
    stylesheet_done_ = Clock::now();
}

std::optional<ThemeSwitchTiming> ThemeSwitchTimer::finish() {
    const auto end = Clock::now();
    ThemeSwitchTiming timing;
    timing.total = std::chrono::duration_cast<std::chrono::milliseconds>(end - start_);
    if (palette_done_) {
        timing.palette = std::chrono::duration_cast<std::chrono::milliseconds>(
            *palette_done_ - start_);
    }
    if (stylesheet_done_) {
        const auto from = palette_done_ ? *palette_done_ : start_;
        timing.stylesheet = std::chrono::duration_cast<std::chrono::milliseconds>(
            *stylesheet_done_ - from);
    }
    palette_done_.reset();
    stylesheet_done_.reset();
    return timing;
}

}  // namespace falcon
