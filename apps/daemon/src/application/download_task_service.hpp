#pragma once

#include <falcon/download_options.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/task_control_service.hpp>

#include <optional>
#include <deque>
#include <map>
#include <mutex>
#include <vector>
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
                                  const DownloadOptions& options,
                                  bool start_immediately = true);

    /// Apply only to eligible tasks, preserving the single-task failure contract.
    std::optional<TaskControlError> control_all(TaskCommandKind command);

    /// Single application entry for task pause/resume/cancel commands.
    TaskControlOutcome control_task(TaskId id, TaskCommandKind command);

private:
    DownloadEngine& engine_;
    TaskStorage* storage_;
    falcon::TaskControlService controls_;
#ifdef FALCON_HAS_SQLITE3
    bool persist_current(TaskId id);
#endif
};

struct TaskLookup {
    std::optional<TaskSnapshot> snapshot;
};

#ifdef FALCON_HAS_SQLITE3
/// Normalize persisted task history to the same core query value as live tasks.
TaskSnapshot task_snapshot_from_record(const TaskRecord& record,
                                      const NodeId& node_id);
#endif

struct TaskCounts {
    std::size_t active = 0, waiting = 0, stopped = 0;
};

struct SyncRequest {
    // Full scans page by immutable task ID. The first page pins a cursor
    // used to replay changes made while the remaining pages were read.
    bool full = false;
    TaskId after = 0;
    std::uint64_t cursor = 0, until = 0;
    std::size_t limit = 128;
};

struct TaskPage {
    bool reset = false, more = false;
    std::uint64_t cursor = 0, until = 0;
    TaskId after = 0;
    std::vector<TaskSnapshot> tasks;
    std::vector<TaskId> deleted;
};

/// Resolves a task from live engine state first, then persistent history.
class TaskQueryService {
public:
    TaskQueryService(DownloadEngine& engine, TaskStorage* storage);
    TaskLookup find(TaskId id) const;
    TaskCounts counts() const;
    std::vector<TaskSnapshot> list(bool stopped, int offset, int limit) const;
    TaskPage sync(const SyncRequest& request);

private:
    void observe_changes(const std::vector<TaskSnapshot>& live);
    std::mutex sync_mutex_;
    std::map<TaskId, std::pair<TaskGeneration, std::uint64_t>> versions_;
    std::uint64_t cursor_ = 0, database_cursor_ = 0;
    std::deque<TaskId> changes_;
    DownloadEngine& engine_;
    TaskStorage* storage_;
};

} // namespace falcon::daemon::application
