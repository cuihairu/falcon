#include "task_recovery_service.hpp"

#ifdef FALCON_HAS_SQLITE3

#include <falcon/output_committer.hpp>

#include <exception>
#include <filesystem>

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
