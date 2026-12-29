#include "task_recovery_service.hpp"

#ifdef FALCON_HAS_SQLITE3

#include <falcon/output_committer.hpp>
#include "application/download_task_service.hpp"
#include "storage/task_credential_store.hpp"

#include <exception>
#include <unordered_set>
#include <filesystem>

namespace falcon::daemon {

TaskRecoveryService::TaskRecoveryService(DownloadEngine& engine,
                                         TaskStorage& storage)
    : engine_(engine), storage_(storage) {}

TaskRecoveryResult TaskRecoveryService::restore() {
    TaskRecoveryResult result;
    if (const auto max_id = storage_.get_max_task_id()) {
        engine_.set_next_task_id(*max_id);
    }

    // Resolve file transitions before validating the old output path. Only
    // a single, regular, size-matched file is unambiguous. Do not overwrite,
    // remove or mark a task failed when both paths exist or neither is valid.
    std::unordered_set<TaskId> unresolved;
    for (const auto& change : storage_.pending_file_changes()) {
        namespace fs = std::filesystem;
        auto inspect = [&](const std::string& path) {
            std::error_code ec;
            const auto status = fs::symlink_status(path, ec);
            if (status.type() == fs::file_type::not_found &&
                (!ec || ec == std::errc::no_such_file_or_directory)) return 0;
            if (ec || !fs::is_regular_file(status)) return -1;
            const auto size = fs::file_size(path, ec);
            return !ec && size == change.size ? 1 : -1;
        };
        const int before = inspect(change.source), after = inspect(change.target);
        if (((before == 1 && after == 0) || (after == 1 && before == 0)) &&
            storage_.finish_file_change(change, after == 1)) continue;
        result.unresolved_files.push_back(change.id);
        unresolved.insert(change.id);
    }

    // Terminal records need no secrets. Resolve active credentials separately
    // so a revoked reference cannot abort recovery of unrelated tasks.
    TaskQueryOptions query;
    query.include_options = false;
    query.require_complete = true;
    const auto records = storage_.list_tasks(query);
    result.stored = records.size();
    for (const auto& record : records) {
        if (unresolved.count(record.id)) continue;
        if (record.status == TaskStatus::Completed) {
            bool committed = true;
            const auto intent = record.output_path + ".falcon.commit";
            std::error_code ec;
            if (!record.output_path.empty() && std::filesystem::exists(intent, ec)) {
                std::string error;
                committed = !ec && OutputCommitter::recover(record.output_path, &error);
            }
            const auto status = record.output_path.empty()
                ? std::filesystem::file_status(std::filesystem::file_type::not_found)
                : std::filesystem::symlink_status(record.output_path, ec);
            const bool regular = committed && !ec && std::filesystem::is_regular_file(status);
            const auto size = regular
                ? std::filesystem::file_size(record.output_path, ec) : 0;
            if (!regular || ec || (record.total_bytes > 0 &&
                                   size != static_cast<std::uint64_t>(record.total_bytes))) {
                storage_.mark_failed(record.id,
                    "Completed task output is missing or does not match persisted size");
                ++result.invalid_completed;
                continue;
            }
            ++result.terminal_skipped;
            continue;
        }
        if (record.status == TaskStatus::Failed ||
            record.status == TaskStatus::Cancelled) {
            ++result.terminal_skipped;
            continue;
        }

        falcon::DownloadTask::Ptr task;
        try {
            // Acquire the reservation for the actual persisted output, even
            // when an earlier run renamed the file or changed its directory.
            const auto full = storage_.get_task(record.id);
            if (!full) {
                result.restore_failures.push_back(record.id);
                continue;
            }
            auto options = full->options;
            if (!record.output_path.empty()) {
                options.output_directory = ".";
                options.output_filename = record.output_path;
            }
            task = engine_.add_task_as_id(record.id, record.url, options);
        } catch (const MissingTaskCredential&) {
            result.restore_failures.push_back(record.id);
            continue;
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

        if (!task->restore_checkpoint(application::task_snapshot_from_record(
                record, engine_.node_id()))) {
            engine_.discard_unstarted_task(record.id);
            result.restore_failures.push_back(record.id);
            continue;
        }
        // Legacy pending rows have no start intent, so remain stationary.
        if (record.status == TaskStatus::Downloading ||
            record.status == TaskStatus::Preparing ||
            (record.status == TaskStatus::Pending && record.run_requested)) {
            result.ready_to_start.push_back(record.id);
        } else if (record.status == TaskStatus::Paused) {
            ++result.paused;
        }
        ++result.restored;
    }
    return result;
}

void TaskRecoveryService::schedule(TaskRecoveryResult& result) {
    for (const auto id : result.ready_to_start) {
        if (engine_.start_task(id)) ++result.started;
        else result.start_failures.push_back(id);
    }
    result.ready_to_start.clear();
}

} // namespace falcon::daemon

#endif // FALCON_HAS_SQLITE3
