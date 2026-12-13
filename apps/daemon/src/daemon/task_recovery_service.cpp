#include "task_recovery_service.hpp"

#ifdef FALCON_HAS_SQLITE3

#include <exception>

namespace falcon::daemon {

TaskRecoveryService::TaskRecoveryService(DownloadEngine& engine,
                                         TaskStorage& storage)
    : engine_(engine), storage_(storage) {}

TaskRecoveryResult TaskRecoveryService::recover() {
    TaskRecoveryResult result;
    if (const auto max_id = storage_.get_max_task_id()) {
        engine_.set_next_task_id(*max_id);
    }

    const auto records = storage_.list_tasks();
    result.stored = records.size();
    for (const auto& record : records) {
        if (record.status == TaskStatus::Completed ||
            record.status == TaskStatus::Failed ||
            record.status == TaskStatus::Cancelled) {
            ++result.terminal_skipped;
            continue;
        }

        falcon::DownloadTask::Ptr task;
        try {
            task = engine_.add_task_as_id(record.id, record.url, record.options);
        } catch (const std::exception&) {
            // A stale or unsupported persisted URL must not prevent other
            // otherwise recoverable tasks from being restored.
            result.restore_failures.push_back(record.id);
            continue;
        }
        if (!task) {
            result.restore_failures.push_back(record.id);
            continue;
        }
        if (!record.output_path.empty()) {
            task->set_output_path(record.output_path);
        }

        if (record.status == TaskStatus::Downloading ||
            record.status == TaskStatus::Preparing) {
            if (engine_.start_task(task->id())) {
                ++result.started;
            } else {
                result.start_failures.push_back(record.id);
            }
        } else if (record.status == TaskStatus::Paused) {
            task->set_status(TaskStatus::Paused);
            ++result.paused;
        }
        ++result.restored;
    }
    return result;
}

} // namespace falcon::daemon

#endif // FALCON_HAS_SQLITE3
