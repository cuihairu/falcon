/**
 * @file task_manager_listener_registry.cpp
 * @brief Listener attachment lifecycle extracted from TaskManager::Impl (ARCH-023)
 */

#include "task_manager_listener_registry.hpp"
#include <algorithm>

namespace falcon::detail {

void TaskListenerRegistry::attach(IEventListener* listener,
                                  const DownloadTask::Ptr& task) {
    if (!task) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (!lease_) {
        auto done = std::make_shared<std::promise<void>>();
        drained_ = done->get_future();
        lease_ = std::shared_ptr<void>(this, [done](void*) { done->set_value(); });
    }
    if (bound_tasks_.size() >= 256 && bound_tasks_.size() % 256 == 0) {
        bound_tasks_.erase(std::remove_if(bound_tasks_.begin(), bound_tasks_.end(),
            [](const auto& weak) { return weak.expired(); }), bound_tasks_.end());
    }
    bound_tasks_.push_back(task);
    task->set_scoped_listener(std::shared_ptr<IEventListener>(lease_, listener));
}

void TaskListenerRegistry::detach_all() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& weak_task : bound_tasks_) {
        if (auto task = weak_task.lock()) {
            task->set_listener(nullptr);
            task->set_output_reservation({});
        }
    }
    bound_tasks_.clear();
    lease_.reset();
    if (drained_.valid()) drained_.wait();
}

std::size_t TaskListenerRegistry::tracked_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bound_tasks_.size();
}

} // namespace falcon::detail
