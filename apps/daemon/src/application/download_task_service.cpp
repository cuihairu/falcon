#include "download_task_service.hpp"

#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#endif

#include <chrono>
#include <utility>

namespace falcon::daemon::application {

DownloadTaskService::DownloadTaskService(DownloadEngine& engine,
                                         TaskStorage* storage)
    : engine_(engine), storage_(storage) {}

CreateTaskOutcome DownloadTaskService::create_task(
    const std::string& url, const DownloadOptions& options) {
    auto task = engine_.add_task(url, options);
    if (!task) {
        return TaskApplicationError{TaskApplicationErrorKind::UnsupportedUrl,
                                    "Unsupported URL"};
    }

#ifdef FALCON_HAS_SQLITE3
    if (storage_) {
        TaskRecord record;
        record.id = task->id();
        record.url = task->url();
        record.output_path = task->output_path();
        record.status = task->status();
        record.progress = task->progress();
        record.total_bytes = task->total_bytes();
        record.downloaded_bytes = task->downloaded_bytes();
        record.speed = task->speed();
        record.error_message = task->error_message();
        record.options = options;
        record.created_at = std::chrono::system_clock::now();
        record.updated_at = record.created_at;

        if (storage_->create_task(record) != task->id()) {
            const bool removed = engine_.discard_unstarted_task(task->id());
            return TaskApplicationError{
                TaskApplicationErrorKind::PersistenceFailed,
                removed
                    ? "Could not persist download task; unstarted engine task was rolled back"
                    : "Could not persist download task and engine rollback failed; task remains pending"};
        }
    }
#endif

    if (!engine_.start_task(task->id())) {
        const bool cancelled = engine_.cancel_task(task->id());
        const bool removed = cancelled && engine_.remove_task(task->id());
        bool record_removed = true;
        bool record_marked_cancelled = true;
#ifdef FALCON_HAS_SQLITE3
        if (storage_) {
            record_removed = storage_->delete_task(task->id());
            if (!record_removed) {
                // A cancelled row is terminal and startup recovery will not restart it.
                record_marked_cancelled =
                    storage_->update_status(task->id(), TaskStatus::Cancelled);
            }
        }
#endif
        std::string message = "Could not start download task";
        if (!removed) message += "; engine rollback failed";
        if (!record_removed && record_marked_cancelled) {
            message += "; cancelled history was retained for recovery";
        } else if (!record_removed) {
            message += "; storage may still recover the previous state";
        }
        return TaskApplicationError{TaskApplicationErrorKind::StartFailed,
                                    std::move(message)};
    }
    return task->id();
}

TaskQueryService::TaskQueryService(DownloadEngine& engine, TaskStorage* storage)
    : engine_(engine), storage_(storage) {}

TaskLookup TaskQueryService::find(TaskId id) const {
    TaskLookup result;
    result.live_task = engine_.get_task(id);
#ifdef FALCON_HAS_SQLITE3
    if (!result.live_task && storage_) {
        result.stored_task = storage_->get_task(id);
    }
#endif
    return result;
}

} // namespace falcon::daemon::application
