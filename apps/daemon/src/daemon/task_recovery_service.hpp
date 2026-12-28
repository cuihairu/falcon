#pragma once

#ifdef FALCON_HAS_SQLITE3

#include "storage/task_storage.hpp"

#include <falcon/download_engine.hpp>

#include <vector>

namespace falcon::daemon {

struct TaskRecoveryResult {
    std::size_t stored = 0;
    std::size_t terminal_skipped = 0;
    std::size_t invalid_completed = 0;
    std::size_t restored = 0;
    std::size_t started = 0;
    std::size_t paused = 0;
    std::vector<TaskId> unresolved_files;
    std::vector<TaskId> restore_failures;
    std::vector<TaskId> start_failures;
    std::vector<TaskId> ready_to_start;
};

/// Rebuilds non-terminal engine tasks from the persistent task repository.
class TaskRecoveryService final {
public:
    TaskRecoveryService(DownloadEngine& engine, TaskStorage& storage);
    TaskRecoveryResult restore();
    void schedule(TaskRecoveryResult& result);

private:
    DownloadEngine& engine_;
    TaskStorage& storage_;
};

} // namespace falcon::daemon

#endif // FALCON_HAS_SQLITE3
