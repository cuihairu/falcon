#include "download_task_service.hpp"

#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#endif

#include <chrono>
#include <utility>

namespace falcon::daemon::application {

DownloadTaskService::DownloadTaskService(DownloadEngine& engine,
                                         TaskStorage* storage)
    : engine_(engine), storage_(storage), controls_(engine) {}

CreateTaskOutcome DownloadTaskService::create_task(
    const std::string& url, const DownloadOptions& options, bool start_immediately) {
    auto task = engine_.add_task(url, options);
    if (!task) {
        return TaskApplicationError{TaskApplicationErrorKind::UnsupportedUrl,
                                    "Unsupported URL"};
    }

#ifdef FALCON_HAS_SQLITE3
    if (storage_) {
        TaskRecord record;
        record.id = task->id();
        record.run_requested = start_immediately;
        record.revision = task->snapshot(engine_.node_id()).revision;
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

    bool persistence_failed = false;
    if (!start_immediately) {
        if (engine_.pause_task(task->id())) {
#ifdef FALCON_HAS_SQLITE3
            persistence_failed = storage_ && !persist_current(task->id());
#endif
            if (!persistence_failed) return task->id();
        }
    } else if (engine_.start_task(task->id())) {
        return task->id();
    }
    {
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
        std::string message = persistence_failed ? "Could not persist suspended task"
                                                 : "Could not start download task";
        if (!removed) message += "; engine rollback failed";
        if (!record_removed && record_marked_cancelled) {
            message += "; cancelled history was retained for recovery";
        } else if (!record_removed) {
            message += "; storage may still recover the previous state";
        }
        return TaskApplicationError{persistence_failed ? TaskApplicationErrorKind::PersistenceFailed
                                                       : TaskApplicationErrorKind::StartFailed,
                                    std::move(message)};
    }
}

#ifdef FALCON_HAS_SQLITE3
bool DownloadTaskService::persist_current(TaskId id) {
    const auto view = engine_.get_task_snapshot(id);
    if (!view) return false;
    const auto result = storage_->commit_checkpoint(*view);
    return result == TaskStorage::CommitResult::Applied ||
           result == TaskStorage::CommitResult::Superseded;
}
#endif

std::optional<TaskControlError> DownloadTaskService::control_all(TaskCommandKind command) {
    std::optional<TaskControlError> failure;
    for (const auto& task : engine_.get_all_tasks()) {
        if (!task || task->is_finished()) continue;
        if ((command == TaskCommandKind::Resume) != (task->status() == TaskStatus::Paused)) continue;
        const auto outcome = control_task(task->id(), command);
        if (const auto* error = std::get_if<TaskControlError>(&outcome)) {
            if (error->kind == TaskControlErrorKind::PersistenceFailed) failure = *error;
        }
    }
    return failure;
}

TaskControlOutcome DownloadTaskService::control_task(
    TaskId id, TaskCommandKind command) {
    const auto result = controls_.execute(id, command);
    if (result == TaskControlResult::NotFound) {
        return TaskControlError{TaskControlErrorKind::NotFound, "Task not found"};
    }
    if (result == TaskControlResult::Unsupported) {
        return TaskControlError{TaskControlErrorKind::Rejected,
                                "Unsupported task control command"};
    }
    const char* rejected_message = "Task control failed";
    const char* persistence_message = "Task control applied in memory, but persistence failed; restart may recover the previous state";
    switch (command) {
        case TaskCommandKind::Pause:
            rejected_message = "Pause failed";
            persistence_message = "Task paused in memory, but persistence failed; restart may recover the previous state";
            break;
        case TaskCommandKind::Resume:
            rejected_message = "Resume failed";
            persistence_message = "Task resumed in memory, but persistence failed; restart may recover the previous state";
            break;
        case TaskCommandKind::Cancel:
            rejected_message = "Remove failed";
            persistence_message = "Task cancelled in memory, but persistence failed; restart may recover the previous state";
            break;
        default:
            return TaskControlError{TaskControlErrorKind::Rejected,
                                    "Unsupported task control command"};
    }
    if (result != TaskControlResult::Applied) {
        return TaskControlError{TaskControlErrorKind::Rejected, rejected_message};
    }
#ifdef FALCON_HAS_SQLITE3
    if (storage_ && !persist_current(id)) {
        return TaskControlError{TaskControlErrorKind::PersistenceFailed,
                                persistence_message};
    }
#endif
    return id;
}

TaskQueryService::TaskQueryService(DownloadEngine& engine, TaskStorage* storage)
    : engine_(engine), storage_(storage) {}

TaskLookup TaskQueryService::find(TaskId id) const {
    TaskLookup result;
    if (const auto task = engine_.get_task(id)) {
        result.snapshot = task->snapshot(engine_.node_id());
        return result;
    }
#ifdef FALCON_HAS_SQLITE3
    if (storage_) {
        if (const auto record = storage_->get_task(id)) {
            result.snapshot = task_snapshot_from_record(*record, engine_.node_id());
        }
    }
#endif
    return result;
}

#ifdef FALCON_HAS_SQLITE3
TaskSnapshot task_snapshot_from_record(const TaskRecord& record,
                                      const NodeId& node_id) {
    TaskSnapshot snapshot;
    snapshot.key = TaskKey{node_id, record.id};
    snapshot.generation = record.generation;
    snapshot.revision = record.revision;
    snapshot.url = record.url;
    snapshot.status = record.status;
    snapshot.priority = TaskPriority::Normal;
    snapshot.downloaded_bytes = record.downloaded_bytes;
    snapshot.total_bytes = record.total_bytes;
    snapshot.speed = record.speed;
    snapshot.progress = static_cast<float>(record.progress);
    snapshot.output_path = record.output_path;
    snapshot.error_message = record.error_message;
    if (record.completed_at) {
        snapshot.completed_at_epoch = std::chrono::duration_cast<
            std::chrono::seconds>(record.completed_at->time_since_epoch()).count();
    }
    return snapshot;
}
#endif

} // namespace falcon::daemon::application
