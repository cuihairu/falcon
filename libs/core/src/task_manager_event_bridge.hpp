/**
 * @file task_manager_event_bridge.hpp
 * @brief Extracted event-facing responsibility of TaskManager::Impl (ARCH-023)
 */

#pragma once

#include <falcon/download_task.hpp>
#include <falcon/event_dispatcher.hpp>

#include <functional>
#include <mutex>
#include <string>
#include <unordered_set>

namespace falcon::detail {

/// Owns the IEventListener-facing behavior previously inlined in
/// TaskManager::Impl: active-task set maintenance, dispatcher fan-out and
/// completion lookup. Public TaskManager API and event semantics are unchanged;
/// extracting it lets event/generation handling be tested in isolation.
class TaskManagerEventBridge {
public:
    using TaskLookup = std::function<DownloadTask::Ptr(TaskId)>;

    TaskManagerEventBridge(EventDispatcher* dispatcher,
                           std::unordered_set<TaskId>& active_tasks,
                           std::mutex& active_mutex,
                           TaskLookup lookup)
        : dispatcher_(dispatcher),
          active_tasks_(active_tasks),
          active_mutex_(active_mutex),
          lookup_(std::move(lookup)) {}

    void set_dispatcher(EventDispatcher* dispatcher) { dispatcher_ = dispatcher; }

    void on_status_changed(TaskId task_id, TaskStatus old_status, TaskStatus new_status);
    void on_progress(const ProgressInfo& progress);
    void on_error(TaskId task_id, const std::string& error_message);
    void on_file_info(TaskId task_id, const FileInfo& info);

private:
    static bool is_active_status(TaskStatus status) {
        return status == TaskStatus::Downloading || status == TaskStatus::Preparing;
    }

    EventDispatcher* dispatcher_;
    std::unordered_set<TaskId>& active_tasks_;
    std::mutex& active_mutex_;
    TaskLookup lookup_;
};

} // namespace falcon::detail
