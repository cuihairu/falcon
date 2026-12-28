#pragma once

#include <falcon/download_engine.hpp>
#include <falcon/task_files/trash_store.hpp>

#include <functional>
#include <mutex>
#include <optional>

namespace falcon {

enum class FileFailure { Invalid, Missing, Busy, Disk, Persistence, Unavailable };
struct FileError {
    FileFailure kind;
    std::string message;
};
using FileResult = std::optional<FileError>;

struct FileChange {
    TaskId id;
    std::string source, target;
    Bytes size;
};

/// Optional durable side of task file operations. A record's compensation
/// captures its complete, backend-specific representation for exact rollback.
struct TaskFileRepository {
    struct Stored {
        TaskSnapshot view;
        std::function<bool()> restore;
    };
    std::function<std::optional<Stored>(TaskId)> lookup;
    std::function<bool(const TaskSnapshot&)> persist;
    std::function<bool(TaskId)> erase;
    std::function<bool()> clear_finished;
    std::function<bool(const FileChange&)> begin;
    std::function<bool(const FileChange&, bool)> finish;
    std::function<bool(TaskId)> has_pending_change;
};

/// The local desktop and daemon use the same validation, mutation and
/// compensation rules. No RPC wire types or SQLite headers are needed here.
class TaskFileService final {
public:
    explicit TaskFileService(DownloadEngine& engine, TaskFileRepository history = {});
    void set_trash_store(TrashStore* store);
    bool has_trash() const;
    FileResult relocate(TaskId id, const std::string& destination, bool move);
    FileResult remove_history(TaskId id);
    FileResult clear_history(std::size_t* removed = nullptr);
    FileResult dispose(TaskId id, bool permanent);
    std::vector<TrashEntry> list_trash() const;
    std::optional<std::string> restore_trash(TaskId id);
    bool purge_trash(TaskId id);
    int clear_trash();

private:
    DownloadEngine& engine_;
    TaskFileRepository history_;
    mutable std::mutex mutex_;
    TrashStore* trash_ = nullptr;
};

} // namespace falcon
