#pragma once

#include <falcon/event_listener.hpp>
#include <falcon/types.hpp>

#include <cstdint>
#include <string>

namespace falcon {

/**
 * @brief Shared checkpoint contract (ARCH-024).
 *
 * Both persistence media (core file state and daemon SQLite tasks) store the
 * same logical checkpoint fields and MUST apply the same recovery rules.
 *
 * Shared fields (TaskCheckpointFields):
 *   task_id, url, output_path, status, downloaded_bytes, total_bytes, speed,
 *   error_message, priority.
 *
 * Medium-specific fields:
 *   - File state: full DownloadOptions (including headers and client certs),
 *     state-format version header (`falcon_task_state <version> <checkpoint>`).
 *   - SQLite: generation/revision monotonic ordering, run_requested start
 *     intent, progress, created_at/updated_at/completed_at, options_json with
 *     credential references, pull_segments bitmap, task_file_operations
 *     intents, schema_meta migration history, WAL mode.
 *
 * Version mapping:
 *   - Shared checkpoint schema version = kTaskCheckpointVersion (1).
 *   - File state format version       = 1..5 (v5 carries checkpoint v1).
 *   - SQLite schema_version           = 1..5 (v5 carries checkpoint v1).
 *
 * Recovery rules:
 *   1. Out-of-range status / priority -> Pending / Normal.
 *   2. File restore degrades active statuses (Preparing/Downloading) to Paused
 *      so restored tasks never auto-start; daemon SQLite restore explicitly
 *      restarts active rows via TaskRecoveryService + run_requested intent.
 *   3. SQLite checkpoint ordering is lexicographic (generation, revision);
 *      older or equal observations are ignored (idempotent under duplicates).
 *   4. A malformed single record must be isolated: healthy records in the
 *      same medium remain readable.
 */
constexpr int kTaskCheckpointVersion = 1;
constexpr int kCheckpointStatusMin = 0;
constexpr int kCheckpointStatusMax = 6;

struct TaskCheckpointFields {
    TaskId task_id = INVALID_TASK_ID;
    std::string url;
    std::string output_path;
    TaskStatus status = TaskStatus::Pending;
    Bytes downloaded_bytes = 0;
    Bytes total_bytes = 0;
    BytesPerSecond speed = 0;
    std::string error_message;
    TaskPriority priority = TaskPriority::Normal;
};

/// Shared status recovery rule for both file restore and SQLite replay.
inline TaskStatus recover_checkpoint_status(int raw) noexcept {
    if (raw < kCheckpointStatusMin || raw > kCheckpointStatusMax) {
        return TaskStatus::Pending;
    }
    const auto status = static_cast<TaskStatus>(raw);
    if (status == TaskStatus::Preparing || status == TaskStatus::Downloading) {
        return TaskStatus::Paused;
    }
    return status;
}

/// Shared priority recovery rule for both file restore and SQLite replay.
inline TaskPriority recover_checkpoint_priority(int raw) noexcept {
    if (raw < static_cast<int>(TaskPriority::Low) ||
        raw > static_cast<int>(TaskPriority::Critical)) {
        return TaskPriority::Normal;
    }
    return static_cast<TaskPriority>(raw);
}

/// Shared monotonic checkpoint comparison: returns true iff `lhs` is strictly
/// newer than `rhs` in (generation, revision) order.
inline bool checkpoint_is_newer(TaskGeneration lhs_gen, std::uint64_t lhs_rev,
                                TaskGeneration rhs_gen,
                                std::uint64_t rhs_rev) noexcept {
    return lhs_gen > rhs_gen || (lhs_gen == rhs_gen && lhs_rev > rhs_rev);
}

} // namespace falcon
