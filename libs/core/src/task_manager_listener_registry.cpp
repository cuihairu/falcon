/**
 * @file task_manager_listener_registry.cpp
 * @brief Listener attachment lifecycle extracted from TaskManager::Impl (ARCH-023)
 */

#include "task_manager_listener_registry.hpp"

namespace falcon::detail {

void TaskListenerRegistry::attach(IEventListener* listener,
                                  const DownloadTask::Ptr& task) {
    if (!task) return;
    task->set_listener(listener);
    std::lock_guard<std::mutex> lock(mutex_);
    bound_tasks_.push_back(task);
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
}

std::size_t TaskListenerRegistry::tracked_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return bound_tasks_.size();
}

} // namespace falcon::detail
