#pragma once

#include "task_storage.hpp"

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace falcon::daemon {

/// Separate from the lossy UI notification queue. Never call SQLite under
/// the task lock. One worker commits immutable snapshots in mutation order.
class TaskCheckpointWriter final : public ITaskCheckpointSink {
public:
    explicit TaskCheckpointWriter(TaskStorage& storage)
        : storage_(storage), worker_([this] { run(); }) {}
    ~TaskCheckpointWriter() override { shutdown(); }

    void enqueue(TaskSnapshot view, bool progress_only) noexcept override {
        const auto id = view.key.task_id;
        try {
            std::lock_guard<std::mutex> lock(mutex_);
            if (closed_) return;
            if (progress_only) {
                const auto now = std::chrono::steady_clock::now();
                auto& last = last_progress_[id];
                // Non-progress observations always include the exact latest
                // byte counts even if the progress callback was throttled.
                if (now - last < std::chrono::seconds(1)) return;
                last = now;
            } else {
                last_progress_.erase(id);
            }
            // Coalesce consecutive progress observations. Pending state
            // changes remain barriers even when another task is very busy.
            auto existing = progress_.find(id);
            if (existing != progress_.end()) {
                *existing->second = std::move(view);
                if (!progress_only) progress_.erase(existing);
            } else {
                queue_.push_back(std::move(view));
                if (progress_only) progress_[id] = &queue_.back();
            }
            ready_.notify_one();
        } catch (...) {
            lost_.store(true);
            ready_.notify_one();
        }
    }

    bool drain(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(mutex_);
        return drained_.wait_for(lock, timeout, [this] {
            return queue_.empty() && active_ == INVALID_TASK_ID;
        }) && failures_.empty() && !lost_.load();
    }

    std::set<TaskId> outstanding() const {
        std::lock_guard<std::mutex> lock(mutex_);
        auto ids = failures_;
        if (active_ != INVALID_TASK_ID) ids.insert(active_);
        for (const auto& view : queue_) ids.insert(view.key.task_id);
        return ids;
    }

    void shutdown() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            closed_ = true;
        }
        ready_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

private:
    void run();

    TaskStorage& storage_;
    mutable std::mutex mutex_;
    std::condition_variable ready_, drained_;
    std::deque<TaskSnapshot> queue_;
    // std::deque preserves references across push_back/pop_front.
    std::map<TaskId, TaskSnapshot*> progress_;
    std::map<TaskId, std::chrono::steady_clock::time_point> last_progress_;
    std::set<TaskId> failures_;
    TaskId active_ = INVALID_TASK_ID;
    std::atomic<bool> lost_{false};
    bool closed_ = false;
    std::thread worker_;
};

} // namespace falcon::daemon
