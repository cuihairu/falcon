#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <chrono>
#include <atomic>

namespace falcon::scheduler {

class CancellationToken {
public:
    bool stop_requested() const noexcept { return flag_ && flag_->load(); }
private:
    explicit CancellationToken(std::shared_ptr<std::atomic_bool> flag) : flag_(std::move(flag)) {}
    std::shared_ptr<std::atomic_bool> flag_;
    friend class Scheduler;
};

class WorkHandle {
public:
    WorkHandle() = default;
    bool cancel() const noexcept;
    bool valid() const noexcept { return static_cast<bool>(flag_); }
private:
    explicit WorkHandle(std::shared_ptr<std::atomic_bool> flag) : flag_(std::move(flag)) {}
    std::shared_ptr<std::atomic_bool> flag_;
    friend class Scheduler;
};

class Scheduler {
public:
    using Work = std::function<void()>;
    using CancellableWork = std::function<void(const CancellationToken&)>;
    enum class Priority : int { Low = 0, Normal = 1, High = 2, Critical = 3 };

    explicit Scheduler(std::size_t worker_count);
    ~Scheduler();
    Scheduler(const Scheduler&) = delete;
    Scheduler& operator=(const Scheduler&) = delete;

    // Returns false after shutdown. Accepted work executes exactly once.
    bool submit(Work work, Priority priority = Priority::Normal);
    WorkHandle submit_cancellable(CancellableWork work, Priority priority = Priority::Normal);
    WorkHandle submit_after(std::chrono::steady_clock::duration delay,
                            CancellableWork work,
                            Priority priority = Priority::Normal);
    void set_concurrency_limit(std::size_t limit);
    void shutdown();

private:
    struct State;
    std::unique_ptr<State> state_;
};

} // namespace falcon::scheduler
