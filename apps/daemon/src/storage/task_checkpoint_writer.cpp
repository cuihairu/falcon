#include "task_checkpoint_writer.hpp"
#include <falcon/logger.hpp>

namespace falcon::daemon {

void TaskCheckpointWriter::run() {
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        ready_.wait(lock, [this] { return closed_ || !queue_.empty(); });
        if (queue_.empty()) return;
        active_ = queue_.front().key.task_id;
        auto progress = progress_.find(active_);
        if (progress != progress_.end() && progress->second == &queue_.front()) {
            progress_.erase(progress);
        }
        auto view = std::move(queue_.front());
        queue_.pop_front();
        lock.unlock();
        const auto result = storage_.commit_checkpoint(view);
        if (result == TaskStorage::CommitResult::Failed) {
            FALCON_LOG_ERROR_STREAM("Checkpoint write failed for task " << active_
                << " at " << view.generation << "/" << view.revision
                << ": " << storage_.get_last_error());
        }
        lock.lock();
        if (result == TaskStorage::CommitResult::Failed) failures_.insert(active_);
        else failures_.erase(active_);
        active_ = INVALID_TASK_ID;
        if (queue_.empty()) drained_.notify_all();
    }
}

} // namespace falcon::daemon
