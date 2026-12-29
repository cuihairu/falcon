/**
 * @file task_manager_event_bridge.cpp
 * @brief Extracted event-facing responsibility of TaskManager::Impl (ARCH-023)
 */

#include "task_manager_event_bridge.hpp"

namespace falcon::detail {

void TaskManagerEventBridge::on_status_changed(TaskId task_id,
                                               TaskStatus old_status,
                                               TaskStatus new_status) {
    if (is_active_status(new_status) && !is_active_status(old_status)) {
        std::lock_guard<std::mutex> lock(active_mutex_);
        active_tasks_.insert(task_id);
    } else if (!is_active_status(new_status) && is_active_status(old_status)) {
        std::lock_guard<std::mutex> lock(active_mutex_);
        active_tasks_.erase(task_id);
    }

    if (dispatcher_) {
        dispatcher_->dispatch_status_changed(task_id, old_status, new_status);
    }

    if (new_status == TaskStatus::Completed &&
        old_status != TaskStatus::Completed && dispatcher_) {
        // The task may have been removed or replaced by a newer generation
        // before the completion observation arrives; only dispatch completed
        // for a task still resolvable through the owner's lookup.
        if (auto task = lookup_(task_id)) {
            dispatcher_->dispatch_completed(
                task_id, task->output_path(), task->total_bytes(), task->elapsed());
        }
    }
}

void TaskManagerEventBridge::on_progress(const ProgressInfo& progress) {
    if (dispatcher_) dispatcher_->dispatch_progress(progress.task_id, progress);
}

void TaskManagerEventBridge::on_error(TaskId task_id, const std::string& error_message) {
    if (dispatcher_) dispatcher_->dispatch_error(task_id, error_message);
}

void TaskManagerEventBridge::on_file_info(TaskId task_id, const FileInfo& info) {
    if (dispatcher_) dispatcher_->dispatch_file_info(task_id, info);
}

} // namespace falcon::detail
