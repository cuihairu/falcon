/**
 * @file task_manager_listener_registry.hpp
 * @brief Listener attachment lifecycle extracted from TaskManager::Impl (ARCH-023)
 */

#pragma once

#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>

#include <mutex>
#include <future>
#include <vector>

namespace falcon::detail {

/// Tracks every task to which the owner attached itself as IEventListener.
/// Detaching on destruction prevents dangling callbacks when a host keeps a
/// DownloadTask::Ptr alive past the owner's lifetime.
class TaskListenerRegistry {
public:
    void attach(IEventListener* listener, const DownloadTask::Ptr& task);
    void detach_all();
    std::size_t tracked_count() const;

private:
    // Every callback copies an alias of this lease under the task mutex.
    std::shared_ptr<void> lease_;
    std::future<void> drained_;
    mutable std::mutex mutex_;
    std::vector<std::weak_ptr<DownloadTask>> bound_tasks_;
};

} // namespace falcon::detail
