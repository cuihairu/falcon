#pragma once

#include <falcon/download_options.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>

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

/// Coordinates task creation across the engine and persistent task storage.
/// Protocol adapters map its typed outcome to their own error format.
class DownloadTaskService {
public:
    DownloadTaskService(DownloadEngine& engine, TaskStorage* storage);

    CreateTaskOutcome create_task(const std::string& url,
                                  const DownloadOptions& options);

private:
    DownloadEngine& engine_;
    TaskStorage* storage_;
};

struct TaskLookup {
    DownloadTask::Ptr live_task;
#ifdef FALCON_HAS_SQLITE3
    std::optional<TaskRecord> stored_task;
#endif

};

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
