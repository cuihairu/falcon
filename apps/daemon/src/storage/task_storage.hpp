/**
 * @file task_storage.hpp
 * @brief SQLite-based task persistence for Falcon daemon
 * @author Falcon Team
 * @date 2025-12-28
 */

#pragma once

#include <falcon/types.hpp>
#include <falcon/download_task.hpp>
#include <falcon/download_options.hpp>
#include <falcon/event_listener.hpp>

#include <cstdint>
#include <string>
#include <vector>
#include <memory>
#include <chrono>
#include <optional>
#include <functional>
#include <map>
#include <unordered_set>

// Forward declaration to avoid SQLite header dependency in public API
struct sqlite3;

namespace falcon::daemon {

class TaskCredentialStore;

/**
 * @brief Persisted task record
 */
struct TaskRecord {
    TaskGeneration generation = 0;
    std::uint64_t revision = 0;
    bool run_requested = false;
    TaskId id = INVALID_TASK_ID;                ///< Task ID
    std::string url;                            ///< Download URL
    std::string output_path;                    ///< Output file path
    TaskStatus status = TaskStatus::Pending;    ///< Task status
    double progress = 0.0;                      ///< Progress (0.0 - 1.0)
    Bytes total_bytes = 0;                      ///< Total file size
    Bytes downloaded_bytes = 0;                 ///< Downloaded bytes
    BytesPerSecond speed = 0;                   ///< Current download speed
    std::string error_message;                  ///< Error message if failed
    TaskPriority priority = TaskPriority::Normal; ///< Shared checkpoint priority
    DownloadOptions options;                    ///< Download options
    std::chrono::system_clock::time_point created_at{};   ///< Creation time
    std::chrono::system_clock::time_point updated_at{};   ///< Last update time
    std::optional<std::chrono::system_clock::time_point> completed_at; ///< Completion time
};

/**
 * @brief One persisted shard row of the multi-source pull bitmap
 *        (P2SP-S3-2, docs/design/p2sp-segmented-pull.md §4).
 *
 * Only completed shards are stored — in-flight work is re-pulled on resume.
 */
struct PullSegmentRow {
    std::uint64_t offset = 0;         ///< Shard start offset within the file
    std::uint64_t length = 0;         ///< Shard length
    std::string source;               ///< Origin URL (diagnostics only)
};

/**
 * @brief Task storage configuration
 */
struct TaskStorageConfig {
    std::string db_path = ":memory:";           ///< Database file path (default: in-memory)
    std::string credential_store_path;          ///< Controlled credential DB; empty = <db_path>.credentials.db (or in-memory when db_path is ":memory:")
    bool auto_create_tables = true;             ///< Automatically create tables on init
    bool enable_wal_mode = true;                ///< Enable Write-Ahead Logging for better performance
    int busy_timeout_ms = 5000;                 ///< SQLite busy timeout
};

/**
 * @brief Outcome of one forward schema migration step.
 */
struct SchemaMigrationStep {
    int to_version = 0;                 ///< Schema version this step installs
    long long applied_at = 0;           ///< Epoch milliseconds recorded in schema_meta
    std::string description = "";       ///< Human-readable note recorded with the version
};

/**
 * @brief Query options for listing tasks
 */
struct TaskQueryMetrics {
    std::size_t candidates = 0;
    std::size_t returned = 0;
    int vm_steps = 0;
};

struct TaskQueryOptions {
    std::optional<TaskStatus> status_filter;    ///< Filter by status
    int limit = 0;                              ///< Max results (0 = unlimited)
    int offset = 0;                             ///< Offset for pagination
    bool order_by_created_desc = true;
    std::vector<TaskStatus> statuses;
    std::unordered_set<TaskId> exclude_ids;
    std::optional<TaskId> after_id;            ///< Stable ascending keyset pagination
    std::string keyword;
    bool include_options = true;
    bool require_complete = false;
    TaskQueryMetrics* metrics = nullptr;          ///< Order by creation time descending
};

/**
 * @brief SQLite-based task persistence layer
 *
 * Provides CRUD operations for download tasks with automatic
 * serialization of download options to JSON.
 *
 * Thread-safe: All public methods are safe to call from multiple threads.
 */
class TaskStorage {
public:
    static constexpr int schema_version = 5;
    struct Changes {
        bool gap = false;
        std::uint64_t cursor = 0;
        std::vector<TaskId> ids;
    };
    Changes changes_since(std::uint64_t cursor) const;
    std::map<TaskStatus, std::size_t> count_by_status(
        const std::unordered_set<TaskId>& exclude_ids) const;
    bool clear_finished();
    struct FileChange {
        TaskId id;
        std::string source;
        std::string target;
        Bytes size;
    };
    /// A change is durable before the filesystem is touched. Finishing changes
    /// only the path and revision, never an unrelated progress or option field.
    bool begin_file_change(const FileChange& change);
    bool finish_file_change(const FileChange& change, bool moved);
    std::vector<FileChange> pending_file_changes() const;
    enum class CommitResult { Applied, Superseded, Missing, Failed };
    /// Atomically commit a complete observation, including error and byte counts.
    CommitResult commit_checkpoint(const TaskSnapshot& snapshot);
    /**
     * @brief Construct a new Task Storage object
     * @param config Storage configuration
     */
    explicit TaskStorage(const TaskStorageConfig& config = {});

    /**
     * @brief Destructor - closes database connection
     */
    ~TaskStorage();

    // Non-copyable
    TaskStorage(const TaskStorage&) = delete;
    TaskStorage& operator=(const TaskStorage&) = delete;

    // Movable
    TaskStorage(TaskStorage&&) noexcept;
    TaskStorage& operator=(TaskStorage&&) noexcept;

    /**
     * @brief Initialize the storage (create tables if needed)
     * @return true on success, false on failure
     */
    bool initialize();

    /**
     * @brief Check if storage is initialized and ready
     * @return true if ready
     */
    bool is_ready() const;

    /// Controlled credential store backing `*_ref` fields in options_json.
    std::shared_ptr<TaskCredentialStore> credential_store() const;

    // === CRUD Operations ===

    /**
     * @brief Create a new task record
     * @param record Task record (id will be assigned)
     * @return Assigned task ID, or INVALID_TASK_ID on failure
     */
    TaskId create_task(const TaskRecord& record);

    /**
     * @brief Get a task by ID
     * @param id Task ID
     * @return Task record, or nullopt if not found
     */
    std::optional<TaskRecord> get_task(TaskId id) const;

    /**
     * @brief Update an existing task
     * @param id Task ID
     * @param record Updated record
     * @return true on success
     */
    bool update_task(TaskId id, const TaskRecord& record);

    /**
     * @brief Delete a task
     * @param id Task ID
     * @return true on success
     */
    bool delete_task(TaskId id);

    /**
     * @brief Check if a task exists
     * @param id Task ID
     * @return true if exists
     */
    bool task_exists(TaskId id) const;

    // === Query Operations ===

    /**
     * @brief List tasks with optional filtering
     * @param options Query options
     * @return List of task records
     */
    std::vector<TaskRecord> list_tasks(const TaskQueryOptions& options = {}) const;

    /**
     * @brief Get tasks by status
     * @param status Task status
     * @return List of matching tasks
     */
    std::vector<TaskRecord> get_tasks_by_status(TaskStatus status) const;

    /**
     * @brief Get all active (downloading/preparing) tasks
     * @return List of active tasks
     */
    std::vector<TaskRecord> get_active_tasks() const;

    /**
     * @brief Get count of tasks by status
     * @param status Task status
     * @return Count
     */
    int count_tasks_by_status(TaskStatus status) const;

    /**
     * @brief Get the highest task id ever stored
     * @return Highest task id, or nullopt if the table is empty
     */
    std::optional<TaskId> get_max_task_id() const;

    /**
     * @brief Get total task count
     * @return Total count
     */
    int count_all_tasks() const;

    // === Batch Operations ===

    /**
     * @brief Update task progress (partial update)
     * @param id Task ID
     * @param downloaded_bytes Downloaded bytes
     * @param progress Progress percentage
     * @param speed Current speed
     * @param total_bytes Total size as currently known; only raises the
     *        stored value (0 = unknown, keeps the existing total)
     * @return true on success
     */
    bool update_progress(TaskId id, Bytes downloaded_bytes, double progress,
                         BytesPerSecond speed, Bytes total_bytes = 0);

    /**
     * @brief Update task status
     * @param id Task ID
     * @param status New status
     * @param error_message Optional error message
     * @return true on success
     */
    bool update_status(TaskId id, TaskStatus status, const std::string& error_message = "");

    /**
     * @brief Mark task as completed
     * @param id Task ID
     * @return true on success
     */
    bool mark_completed(TaskId id);

    /**
     * @brief Mark task as failed
     * @param id Task ID
     * @param error_message Error description
     * @return true on success
     */
    bool mark_failed(TaskId id, const std::string& error_message);

    // === P2SP-S3-2 分片位图（docs/design/p2sp-segmented-pull.md §4）====

    /**
     * @brief Load the persisted completed-shard rows for a task key
     *        (task key = std::string of the numeric TaskId).
     * @param task_key Task key
     * @return Completed shard rows (empty when none stored)
     */
    std::vector<PullSegmentRow> load_pull_segments(const std::string& task_key);

    /**
     * @brief Upsert one completed shard row (replaces any row at the same
     *        offset).
     * @param task_key Task key
     * @param offset Shard start offset
     * @param length Shard length
     * @param source Origin URL (diagnostics only)
     * @return true on success
     */
    bool upsert_pull_segment(const std::string& task_key, std::uint64_t offset,
                             std::uint64_t length, const std::string& source);

    /**
     * @brief Delete every shard row for a task key.
     * @param task_key Task key
     * @return true on success
     */
    bool clear_pull_segments(const std::string& task_key);

    // === Maintenance Operations ===

    /**
     * @brief Delete all completed tasks older than specified days
     * @param retention_days Days to retain
     * @return Number of deleted tasks
     */
    int cleanup_completed_tasks(int retention_days = 7);

    /**
     * @brief Delete all tasks (use with caution)
     * @return true on success
     */
    bool delete_all_tasks();

    /**
     * @brief Vacuum the database to reclaim space
     * @return true on success
     */
    bool vacuum();

    /**
     * @brief Get the database file path
     * @return Database path
     */
    std::string get_db_path() const;

    /**
     * @brief Get last error message
     * @return Error message
     */
    std::string get_last_error() const;

    // === Schema migration ===

    /**
     * @brief Get the schema version currently recorded in schema_meta
     * @return Schema version (0 when schema_meta does not exist yet)
     */
    int get_schema_version() const;

    /**
     * @brief Get the schema migration history recorded in schema_meta
     * @return One entry per recorded version, oldest first; empty when no
     *         schema_meta table exists
     */
    std::vector<SchemaMigrationStep> schema_migrations() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace falcon::daemon
