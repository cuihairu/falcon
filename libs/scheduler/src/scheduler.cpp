#include <falcon/scheduler/scheduler.hpp>

#include <condition_variable>
#include <algorithm>
#include <queue>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <vector>

namespace falcon::scheduler {

struct Scheduler::State {
    struct Entry {
        Priority priority;
        std::uint64_t sequence;
        std::chrono::steady_clock::time_point due;
        CancellableWork work;
        std::shared_ptr<std::atomic_bool> cancelled;
    };
    struct LowerPriority {
        bool operator()(const Entry& a, const Entry& b) const {
            if (a.due != b.due) return a.due > b.due;
            if (a.priority != b.priority)
                return static_cast<int>(a.priority) < static_cast<int>(b.priority);
            return a.sequence > b.sequence;
        }
    };
    std::mutex mutex;
    std::condition_variable ready;
    std::priority_queue<Entry, std::vector<Entry>, LowerPriority> queue;
    std::vector<std::shared_ptr<std::atomic_bool>> active;
    std::uint64_t next_sequence = 0;
    std::size_t concurrency_limit = 0;
    std::size_t active_count = 0;
    bool stopping = false;
    std::vector<std::thread> workers;

    void worker_loop() {
        for (;;) {
            Entry entry;
            bool run = false;
            {
                std::unique_lock lock(mutex);
                ready.wait(lock, [this] {
                    return stopping || (!queue.empty() && active_count < concurrency_limit);
                });
                if (stopping && queue.empty()) return;
                if (queue.empty()) continue;
                while (!stopping && active_count < concurrency_limit && !queue.empty() &&
                       queue.top().due > std::chrono::steady_clock::now()) {
                    ready.wait_until(lock, queue.top().due);
                }
                if (stopping && queue.empty()) return;
                if (queue.empty() || active_count >= concurrency_limit ||
                    queue.top().due > std::chrono::steady_clock::now()) continue;

                entry = queue.top();
                queue.pop();
                // Decide once: a cancellation that lands between claiming the
                // entry and starting work must not leave active_count
                // incremented with no matching decrement (slot leak).
                run = !entry.cancelled->load();
                if (run) {
                    active.push_back(entry.cancelled);
                    ++active_count;
                }
            }

            if (run) {
                try { entry.work(CancellationToken(entry.cancelled)); }
                catch (...) { /* isolate work item failures */ }
                std::lock_guard lock(mutex);
                auto it = std::find(active.begin(), active.end(), entry.cancelled);
                if (it != active.end()) {
                    active.erase(it);
                    --active_count;
                }
            }
            ready.notify_all();
        }
    }
};

Scheduler::Scheduler(std::size_t worker_count) : state_(std::make_unique<State>()) {
    if (worker_count == 0) throw std::invalid_argument("worker_count must be positive");
    state_->workers.reserve(worker_count);
    state_->concurrency_limit = worker_count;
    for (std::size_t i = 0; i < worker_count; ++i) {
        state_->workers.emplace_back([state = state_.get()] { state->worker_loop(); });
    }
}

void Scheduler::set_concurrency_limit(std::size_t limit) {
    if (limit == 0) throw std::invalid_argument("concurrency limit must be positive");
    std::lock_guard lock(state_->mutex);
    if (state_->stopping) return;
    state_->concurrency_limit = limit;
    while (state_->workers.size() < limit) {
        state_->workers.emplace_back([state = state_.get()] { state->worker_loop(); });
    }
    state_->ready.notify_all();
}

Scheduler::~Scheduler() { shutdown(); }

bool Scheduler::submit(Work work, Priority priority) {
    if (!work) return false;
    return submit_cancellable([work = std::move(work)](const CancellationToken&) { work(); }, priority).valid();
}

bool WorkHandle::cancel() const noexcept {
    if (!flag_) return false;
    bool expected = false;
    return flag_->compare_exchange_strong(expected, true);
}

WorkHandle Scheduler::submit_cancellable(CancellableWork work, Priority priority) {
    if (!work) return {};
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard lock(state_->mutex);
        if (state_->stopping) return {};
        state_->queue.push(State::Entry{priority, state_->next_sequence++,
            std::chrono::steady_clock::time_point::min(), std::move(work), cancelled});
    }
    state_->ready.notify_one();
    return WorkHandle(std::move(cancelled));
}

WorkHandle Scheduler::submit_after(std::chrono::steady_clock::duration delay,
                                   CancellableWork work,
                                   Priority priority) {
    if (!work) return {};
    auto cancelled = std::make_shared<std::atomic_bool>(false);
    {
        std::lock_guard lock(state_->mutex);
        if (state_->stopping) return {};
        state_->queue.push(State::Entry{priority, state_->next_sequence++,
            std::chrono::steady_clock::now() + std::max(delay, std::chrono::steady_clock::duration::zero()),
            std::move(work), cancelled});
    }
    state_->ready.notify_one();
    return WorkHandle(std::move(cancelled));
}

void Scheduler::shutdown() {
    if (!state_) return;
    {
        std::lock_guard lock(state_->mutex);
        state_->stopping = true;
        while (!state_->queue.empty()) {
            state_->queue.top().cancelled->store(true);
            state_->queue.pop();
        }
        for (const auto& cancellation : state_->active) cancellation->store(true);
    }
    state_->ready.notify_all();
    for (auto& worker : state_->workers)
        if (worker.joinable()) worker.join();
    state_->workers.clear();
}

} // namespace falcon::scheduler
