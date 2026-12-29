#include <falcon/task_files/task_file_service.hpp>

#include <falcon/detail/remove_output_file.hpp>
#include <falcon/protocols/fs_rename.hpp>

#include <filesystem>
#ifdef _WIN32
#include <windows.h>
#elif defined(__linux__)
#include <sys/syscall.h>
#include <unistd.h>
#include <fcntl.h>
#elif defined(__APPLE__)
#include <stdio.h>
#endif
#include <utility>

namespace falcon {
namespace fs = std::filesystem;

TaskFileService::TaskFileService(DownloadEngine& engine, TaskFileRepository history)
    : engine_(engine), history_(std::move(history)) {}

void TaskFileService::set_trash_store(TrashStore* store) {
    std::lock_guard<std::mutex> lock(mutex_);
    trash_ = store;
}

bool TaskFileService::has_trash() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return trash_ != nullptr;
}

namespace {
// Reserve the destination as part of the move, including on rollback.
void rename_exclusive(const fs::path& from, const fs::path& to, std::error_code& ec) {
#ifdef _WIN32
    if (!MoveFileExW(from.c_str(), to.c_str(), 0))
        ec.assign(GetLastError(), std::system_category());
#else
#if defined(__linux__) && defined(SYS_renameat2) && defined(RENAME_NOREPLACE)
    if (::syscall(SYS_renameat2, AT_FDCWD, from.c_str(), AT_FDCWD, to.c_str(),
                  RENAME_NOREPLACE) == 0) return;
    if (errno != ENOSYS && errno != EINVAL && errno != EOPNOTSUPP) {
        ec.assign(errno, std::generic_category());
        return;
    }
#elif defined(__APPLE__) && defined(RENAME_EXCL)
    if (::renamex_np(from.c_str(), to.c_str(), RENAME_EXCL) == 0) return;
    if (errno != ENOTSUP) {
        ec.assign(errno, std::generic_category());
        return;
    }
#endif
    // Regular files only. If unlink fails, retain both names for recovery.
    fs::create_hard_link(from, to, ec);
    if (!ec) fs::remove(from, ec);
#endif
}

auto move_exclusive(const fs::path& from, const fs::path& to) {
    return protocols::detail::move_with_fallback_fn(rename_exclusive, from, to,
        protocols::detail::default_publish_retry_delays_ms());
}

bool absent(const fs::path& path) {
    std::error_code ec;
    const auto status = fs::symlink_status(path, ec);
    return status.type() == fs::file_type::not_found &&
           (!ec || ec == std::errc::no_such_file_or_directory);
}

FileError missing_task() { return {FileFailure::Missing, "Task not found"}; }

FileError pending_change() {
    return {FileFailure::Persistence, "Unresolved output operation; check the journal before retrying"};
}
} // namespace

FileResult TaskFileService::relocate(TaskId id, const std::string& destination, bool move) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (destination.empty() || destination.find('\0') != std::string::npos ||
        (!move && (destination == "." || destination == ".." ||
                   destination.find_first_of("/\\") != std::string::npos ||
                   fs::path(destination).has_root_path()))) {
        return FileError{FileFailure::Invalid, move ? "Invalid target directory" : "Invalid filename"};
    }
    auto task = engine_.get_task(id);
    const auto record = history_.lookup ? history_.lookup(id) : std::nullopt;
    if (!task && !record) return missing_task();
    const auto view = task ? task->snapshot(engine_.node_id()) : record->view;
    if (view.output_path.empty()) return missing_task();
    if (view.status != TaskStatus::Completed)
        return FileError{FileFailure::Busy, "Task is not completed"};
    const fs::path source(view.output_path);
    const fs::path target = move ? fs::path(destination) / source.filename()
                                 : source.parent_path() / destination;
    if (target == source || !absent(target)) {
        return FileError{FileFailure::Invalid,
            move ? "Invalid target directory or target already exists"
                 : "Invalid filename or target already exists"};
    }
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(source, ec)) || ec)
        return FileError{FileFailure::Disk, "Output is not a regular file"};
    const auto size = fs::file_size(source, ec);
    if (ec) return FileError{FileFailure::Disk, ec.message()};
    if (move) {
        fs::create_directories(target.parent_path(), ec);
        if (ec) return FileError{FileFailure::Invalid, "Invalid target directory: " + ec.message()};
    }
    const FileChange change{id, view.output_path, target.string(), static_cast<Bytes>(size)};
    if (record && ((task && !history_.persist(view)) || !history_.begin(change))) {
        return FileError{FileFailure::Persistence, "Cannot record output operation; file unchanged"};
    }

    const auto result = move_exclusive(source, target);
    if (!result.ok) {
        const bool conflict = result.ec == std::errc::file_exists;
        if (record && ((!conflict && !absent(target)) || !history_.finish(change, false))) return pending_change();
        return FileError{FileFailure::Disk, result.error};
    }
    if (record && !history_.finish(change, true)) {
        // Never overwrite a newly created file at the original location.
        if (absent(source) && move_exclusive(target, source).ok) {
            if (!history_.finish(change, false)) return pending_change();
            return FileError{FileFailure::Persistence,
                "Could not update task output; file returned to original location"};
        }
        if (task) task->set_output_path(change.target);
        return FileError{FileFailure::Persistence,
            "Could not update task output or roll back; operation retained for startup recovery"};
    }
    if (task) task->set_output_path(change.target);
    return {};
}

FileResult TaskFileService::remove_history(TaskId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto task = engine_.get_task(id);
    if (task && !task->is_finished())
        return FileError{FileFailure::Invalid, "Task cannot be removed while active"};
    const auto record = history_.lookup ? history_.lookup(id) : std::nullopt;
    if (!task && !record) return missing_task();
    if (record && !history_.erase(id)) {
        return FileError{FileFailure::Persistence, "Failed to delete stored task; engine state was retained"};
    }
    if (task && !engine_.remove_task(id)) {
        if (record && !record->restore())
            return FileError{FileFailure::Persistence,
                             "Engine task removal failed and stored record compensation failed"};
        return FileError{FileFailure::Invalid, "Task removal failed; stored record was restored"};
    }
    return {};
}

FileResult TaskFileService::clear_history(std::size_t* removed) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (history_.clear_finished && !history_.clear_finished())
        return FileError{FileFailure::Persistence,
                         "Purge partially changed storage; remaining engine tasks were retained"};
    const auto n = engine_.remove_finished_tasks();
    if (removed) *removed = n;
    return {};
}

FileResult TaskFileService::dispose(TaskId id, bool permanent) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!permanent && !trash_) return FileError{FileFailure::Unavailable, "Trash store unavailable"};
    if (history_.has_pending_change && history_.has_pending_change(id)) return pending_change();
    const auto task = engine_.get_task(id);
    auto record = history_.lookup ? history_.lookup(id) : std::nullopt;
    if (!task && !record) return missing_task();
    if (task && task->get_seed_info().seeding_active) {
        return FileError{FileFailure::Busy, "Stop the task or seeding before deleting it"};
    }
    if (permanent && task && !task->is_finished() &&
        !engine_.cancel_task(id) && !task->is_finished())
        return FileError{FileFailure::Busy, "Stop the task or seeding before deleting it"};
    auto view = task ? task->snapshot(engine_.node_id()) : record->view;
    const bool completed = view.status == TaskStatus::Completed;
    if (permanent) {
        if (completed) {
            const auto error = detail::remove_output_file(view.output_path);
            if (!error.empty()) return FileError{FileFailure::Disk, error};
        }
    } else {
        TrashEntry entry;
        entry.id = id;
        entry.url = view.url;
        entry.output_path = view.output_path;
        entry.total_bytes = view.total_bytes;
        entry.status = completed ? "completed" :
            view.status == TaskStatus::Failed ? "failed" : "cancelled";
        std::error_code ec;
        const bool move = completed && !entry.output_path.empty() &&
            fs::is_regular_file(fs::symlink_status(entry.output_path, ec));
        if (!trash_->add(entry, move ? entry.output_path : std::string{}))
            return FileError{FileFailure::Persistence, "Could not persist trash entry; task remains available"};
    }

    // A failed manifest write must not cancel a running transfer. If
    // publication won the race, retry with the now-completed output.
    if (!permanent && task && !completed) {
        if (!task->is_finished()) engine_.cancel_task(id);
        if (!task->is_finished() || task->status() == TaskStatus::Completed) {
            const bool undone = trash_->restore(id).has_value();
            return FileError{FileFailure::Busy, undone
                ? "Task changed during removal; retry"
                : "Task changed during removal and trash rollback failed"};
        }
        view = task->snapshot(engine_.node_id());
    }
    if (task && record) {
        if (!history_.persist(view)) {
            const bool undone = permanent || trash_->restore(id).has_value();
            return FileError{FileFailure::Persistence, undone
                ? "Could not persist task state before removal"
                : "Task persistence and trash rollback failed"};
        }
        record = history_.lookup(id);
        if (!record) {
            if (!permanent) trash_->restore(id);
            return missing_task();
        }
    }

    if (record && !history_.erase(id)) {
        if (permanent)
            return FileError{FileFailure::Persistence,
                "Output file was deleted, but stored task removal failed; task record was retained"};
        return FileError{FileFailure::Persistence, trash_->restore(id)
            ? "Failed to remove stored task; trash entry was rolled back"
            : "Failed to remove stored task and trash rollback failed; entry remains recoverable"};
    }
    if (task && !engine_.remove_task(id)) {
        const bool record_restored = !record || record->restore();
        const bool file_restored = permanent || trash_->restore(id).has_value();
        if (!record_restored || !file_restored)
            return FileError{FileFailure::Persistence, "Task removal and compensation failed; inspect stored task and trash"};
        return FileError{FileFailure::Busy, permanent
            ? "Output file was deleted; task removal failed and stored record was restored when available"
            : "Failed to remove task; trash entry was rolled back"};
    }
    return {};
}

std::vector<TrashEntry> TaskFileService::list_trash() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return trash_ ? trash_->list() : std::vector<TrashEntry>{};
}

std::optional<std::string> TaskFileService::restore_trash(TaskId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return trash_ ? trash_->restore(id) : std::nullopt;
}

bool TaskFileService::purge_trash(TaskId id) {
    std::lock_guard<std::mutex> lock(mutex_);
    return trash_ && trash_->purge(id);
}

int TaskFileService::clear_trash() {
    std::lock_guard<std::mutex> lock(mutex_);
    return trash_ ? trash_->clear() : 0;
}

} // namespace falcon
