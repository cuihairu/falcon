#pragma once

#include <falcon/download_options.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/task_control_service.hpp>

#include <optional>
#include <string>
#include <variant>

#ifdef FALCON_HAS_SQLITE3
#include "storage/task_storage.hpp"
#endif

namespace falcon::daemon {
class TaskStorage;
}

namespace falcon::daemon::application {

enum class TaskApplicationErrorKind {
    UnsupportedUrl,
    PersistenceFailed,
    StartFailed,
};

struct TaskApplicationError {
    TaskApplicationErrorKind kind;
    std::string message;
};

using CreateTaskOutcome = std::variant<TaskId, TaskApplicationError>;

enum class TaskControlErrorKind { NotFound, Rejected, PersistenceFailed };

struct TaskControlError {
    TaskControlErrorKind kind;
    std::string message;
};

using TaskControlOutcome = std::variant<TaskId, TaskControlError>;

/// Coordinates task creation across the engine and persistent task storage.
/// Protocol adapters map its typed outcome to their own error format.
class DownloadTaskService {
public:
    DownloadTaskService(DownloadEngine& engine, TaskStorage* storage);

    CreateTaskOutcome create_task(const std::string& url,
                                  const DownloadOptions& options);

    /// Single application entry for task pause/resume/cancel commands.
    TaskControlOutcome control_task(TaskId id, TaskCommandKind command);

private:
    DownloadEngine& engine_;
    TaskStorage* storage_;
    falcon::TaskControlService controls_;
};

struct TaskLookup {
    std::optional<TaskSnapshot> snapshot;
};

#ifdef FALCON_HAS_SQLITE3
/// Normalize persisted task history to the same core query value as live tasks.
TaskSnapshot task_snapshot_from_record(const TaskRecord& record,
                                      const NodeId& node_id);
#endif

/// Resolves a task from live engine state first, then persistent history.
class TaskQueryService {
public:
    TaskQueryService(DownloadEngine& engine, TaskStorage* storage);
    TaskLookup find(TaskId id) const;

private:
    DownloadEngine& engine_;
    TaskStorage* storage_;
};

} // namespace falcon::daemon::application
