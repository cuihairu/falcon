/**
 * @file task_storage.cpp
 * @brief SQLite-based task persistence implementation
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "task_storage.hpp"
#include <falcon/logger.hpp>

#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <mutex>
#include <sstream>
#include <iomanip>
#include <cstdint>
#include <chrono>
#include <functional>

namespace falcon::daemon {

// SQL schema version — the version this binary migrates a database TO.
// Bump together with a new trailing entry in schema_steps().
constexpr int SCHEMA_VERSION = 1;

// SQL statements
constexpr const char* CREATE_TASKS_TABLE = R"sql(
CREATE TABLE IF NOT EXISTS tasks (
    id INTEGER PRIMARY KEY,
    url TEXT NOT NULL,
    output_path TEXT,
    status INTEGER NOT NULL DEFAULT 0,
    progress REAL NOT NULL DEFAULT 0.0,
    total_bytes INTEGER NOT NULL DEFAULT 0,
    downloaded_bytes INTEGER NOT NULL DEFAULT 0,
    speed INTEGER NOT NULL DEFAULT 0,
    error_message TEXT,
    options_json TEXT,
    created_at INTEGER NOT NULL,
    updated_at INTEGER NOT NULL,
    completed_at INTEGER
);
)sql";

constexpr const char* CREATE_INDEX_STATUS = R"sql(
CREATE INDEX IF NOT EXISTS idx_tasks_status ON tasks(status);
)sql";

constexpr const char* CREATE_INDEX_CREATED = R"sql(
CREATE INDEX IF NOT EXISTS idx_tasks_created ON tasks(created_at);
)sql";

// P2SP-S3-2 分片位图（docs/design/p2sp-segmented-pull.md §4）：只落已完成的
// 分片行（在途分片恢复时重拉）。task_id 用任务的持久化 id 的字符串形态做键
// （引擎内 TaskId 是数值，位图接缝按字符串键寻址）。
constexpr const char* CREATE_PULL_SEGMENTS_TABLE = R"sql(
CREATE TABLE IF NOT EXISTS pull_segments (
    task_id TEXT NOT NULL,
    offset INTEGER NOT NULL,
    length INTEGER NOT NULL,
    state INTEGER NOT NULL DEFAULT 2,
    source TEXT,
    PRIMARY KEY (task_id, offset)
);
)sql";

// ---------------------------------------------------------------------------
// 结构版本元表（schema_meta）与正向迁移
//
// 此前没有版本记录：SCHEMA_VERSION 是 [[maybe_unused]] 死常量，建表全靠
// CREATE TABLE IF NOT EXISTS。该语句对「已存在」的表是空操作，因此一旦未来给
// tasks 加列，旧库不会补列——不报错，只是新版本读不到字段。schema_meta 让
// 每次结构变化显式登记，升级路径可审计。
// ---------------------------------------------------------------------------
constexpr const char* CREATE_SCHEMA_META_TABLE = R"sql(
CREATE TABLE IF NOT EXISTS schema_meta (
    version INTEGER NOT NULL,
    applied_at INTEGER NOT NULL,
    description TEXT NOT NULL,
    PRIMARY KEY (version)
);
)sql";

/// @brief 一个正向迁移步骤：把库从 from_version 推到 from_version+1。
struct SchemaStep {
    int from_version = 0;
    const char* description = "";
    // 空的 apply = 仅登记版本号、无 DDL（用于给既有版本补录历史记录）。
    std::function<bool(sqlite3*)> apply;
};

namespace {

/// sqlite3_exec 的错误串不外抛，由调用方决定怎么报。
bool exec_on(sqlite3* db, const char* sql, std::string& err) {
    char* err_msg = nullptr;
    const int rc = sqlite3_exec(db, sql, nullptr, nullptr, &err_msg);
    if (rc != SQLITE_OK) {
        err = err_msg ? err_msg : "Unknown error";
        sqlite3_free(err_msg);
        return false;
    }
    return true;
}

/// schema_meta 里的最高版本；表不存在时返回 0（全新库或迁移前的旧库）。
int read_schema_version(sqlite3* db, std::string& err) {
    sqlite3_stmt* stmt = nullptr;
    const char* sql = "SELECT COALESCE(MAX(version), 0) FROM schema_meta;";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db);
        sqlite3_finalize(stmt);
        return -1;
    }
    int version = 0;
    if (sqlite3_step(stmt) == SQLITE_ROW) {
        version = sqlite3_column_int(stmt, 0);
    }
    sqlite3_finalize(stmt);
    return version;
}

/// 该版本是否已登记过。
bool version_recorded(sqlite3* db, int version, std::string& err) {
    sqlite3_stmt* stmt = nullptr;
    const char* sql = "SELECT 1 FROM schema_meta WHERE version = ?;";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db);
        return false;
    }
    sqlite3_bind_int(stmt, 1, version);
    const bool found = (sqlite3_step(stmt) == SQLITE_ROW);
    sqlite3_finalize(stmt);
    return found;
}

/// 登记一条迁移记录（幂等：已存在则忽略）。
bool record_version(sqlite3* db, int version, const char* description, std::string& err) {
    sqlite3_stmt* stmt = nullptr;
    const char* sql =
        "INSERT OR IGNORE INTO schema_meta (version, applied_at, description) "
        "VALUES (?, ?, ?);";
    if (sqlite3_prepare_v2(db, sql, -1, &stmt, nullptr) != SQLITE_OK) {
        err = sqlite3_errmsg(db);
        return false;
    }
    const auto now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    sqlite3_bind_int(stmt, 1, version);
    sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(now_ms));
    sqlite3_bind_text(stmt, 3, description, -1, SQLITE_TRANSIENT);
    const bool ok = (sqlite3_step(stmt) == SQLITE_DONE);
    if (!ok) {
        err = sqlite3_errmsg(db);
    }
    sqlite3_finalize(stmt);
    return ok;
}

} // namespace

/// 有序迁移表。新增结构变化时在末尾追加一步并把 SCHEMA_VERSION 提到新值；
/// 每步的 DDL 必须对「已经跑过该步」的库幂等，重跑只做登记。
const std::vector<SchemaStep>& schema_steps() {
    static const std::vector<SchemaStep> steps = {
        // v0 -> v1：初始结构（tasks + 两个索引 + pull_segments 位图）。
        // 全新库走 DDL；迁移前就有表的老库，这几条 CREATE ... IF NOT EXISTS
        // 是空操作，只把版本补录成 1，行为与此前完全一致。
        {0, "baseline: tasks, idx_tasks_status, idx_tasks_created, pull_segments",
         [](sqlite3* db) {
             std::string err;
             return exec_on(db, CREATE_TASKS_TABLE, err)
                 && exec_on(db, CREATE_INDEX_STATUS, err)
                 && exec_on(db, CREATE_INDEX_CREATED, err)
                 && exec_on(db, CREATE_PULL_SEGMENTS_TABLE, err);
         }},
    };
    return steps;
}

/**
 * @brief Implementation class (PIMPL pattern)
 */
class TaskStorage::Impl {
public:
    explicit Impl(const TaskStorageConfig& config) : config_(config), db_(nullptr) {}

    ~Impl() {
        close();
    }

    bool initialize() {
        std::lock_guard<std::mutex> lock(mutex_);

        if (db_) return true;  // Already initialized

        // Open database
        int flags = SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE;
        int rc = sqlite3_open_v2(config_.db_path.c_str(), &db_, flags, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            sqlite3_close(db_);
            db_ = nullptr;
            return false;
        }

        // Set busy timeout
        sqlite3_busy_timeout(db_, config_.busy_timeout_ms);

        // Enable WAL mode for better concurrency
        if (config_.enable_wal_mode) {
            exec_sql("PRAGMA journal_mode=WAL;");
            // WAL 下 NORMAL 只在 checkpoint 落盘；进度每秒写库时显著降低
            // fsync 开销（断电最多丢最后的事务，不会损坏库）
            exec_sql("PRAGMA synchronous=NORMAL;");
        }

        // Create tables (schema_meta first, then run pending migrations)
        if (config_.auto_create_tables) {
            if (!migrate_schema()) {
                close();
                return false;
            }
        }

        return true;
    }

    bool is_ready() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return db_ != nullptr;
    }

    TaskId create_task(const TaskRecord& record) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return INVALID_TASK_ID;

        // Serialize options to JSON
        nlohmann::json options_json = serialize_options(record.options);

        auto created_ts = std::chrono::duration_cast<std::chrono::milliseconds>(
            record.created_at.time_since_epoch()).count();
        auto updated_ts = std::chrono::duration_cast<std::chrono::milliseconds>(
            record.updated_at.time_since_epoch()).count();

        // record.id 有效时按其插入（daemon 的 RPC addUri 会把引擎任务 id
        // 写入 record.id，storage 与引擎的 id 必须一致，否则后续
        // update_status/delete_task 等按 id 的操作会落错行）；否则由
        // SQLite 自增分配，保持原有调用方的行为。
        const bool explicit_id = (record.id != INVALID_TASK_ID);
        const char* sql = explicit_id
            ? R"sql(
            INSERT INTO tasks (id, url, output_path, status, progress, total_bytes,
                               downloaded_bytes, speed, error_message, options_json,
                               created_at, updated_at, completed_at)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
        )sql"
            : R"sql(
            INSERT INTO tasks (url, output_path, status, progress, total_bytes,
                               downloaded_bytes, speed, error_message, options_json,
                               created_at, updated_at, completed_at)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return INVALID_TASK_ID;
        }

        int bind_index = 1;
        if (explicit_id) {
            sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(record.id));
        }
        sqlite3_bind_text(stmt, bind_index++, record.url.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, bind_index++, record.output_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, bind_index++, static_cast<int>(record.status));
        sqlite3_bind_double(stmt, bind_index++, record.progress);
        sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(record.total_bytes));
        sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(record.downloaded_bytes));
        sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(record.speed));
        sqlite3_bind_text(stmt, bind_index++, record.error_message.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, bind_index++, options_json.dump().c_str(), -1, SQLITE_TRANSIENT);
        // 三个时间戳必须走递增的 bind_index——显式 id 变体比自增变体多占一个
        // 参数位，固定下标会把 created_ts 绑到 options_json 上、completed_at
        // （第 13 个占位符）完全漏绑成 NULL（重启后 completedAt 字段丢失）。
        sqlite3_bind_int64(stmt, bind_index++, created_ts);
        sqlite3_bind_int64(stmt, bind_index++, updated_ts);
        sqlite3_bind_int64(stmt, bind_index++, record.completed_at.has_value() ?
            std::chrono::duration_cast<std::chrono::milliseconds>(
                record.completed_at->time_since_epoch()).count() : 0);

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return INVALID_TASK_ID;
        }

        TaskId id = static_cast<TaskId>(sqlite3_last_insert_rowid(db_));
        return id;
    }

    std::optional<TaskRecord> get_task(TaskId id) const {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return std::nullopt;

        const char* sql = R"sql(
            SELECT id, url, output_path, status, progress, total_bytes,
                   downloaded_bytes, speed, error_message, options_json,
                   created_at, updated_at, completed_at
            FROM tasks WHERE id = ?;
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return std::nullopt;
        }

        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(id));

        std::optional<TaskRecord> result;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            result = parse_task_record(stmt);
        }

        sqlite3_finalize(stmt);
        return result;
    }

    bool update_task(TaskId id, const TaskRecord& record) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        nlohmann::json options_json = serialize_options(record.options);

        auto updated_ts = std::chrono::duration_cast<std::chrono::milliseconds>(
            record.updated_at.time_since_epoch()).count();
        auto completed_ts = record.completed_at.has_value() ?
            std::chrono::duration_cast<std::chrono::milliseconds>(
                record.completed_at->time_since_epoch()).count() : 0;

        const char* sql = R"sql(
            UPDATE tasks SET
                url = ?, output_path = ?, status = ?, progress = ?,
                total_bytes = ?, downloaded_bytes = ?, speed = ?,
                error_message = ?, options_json = ?, updated_at = ?, completed_at = ?
            WHERE id = ?;
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        sqlite3_bind_text(stmt, 1, record.url.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 2, record.output_path.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int(stmt, 3, static_cast<int>(record.status));
        sqlite3_bind_double(stmt, 4, record.progress);
        sqlite3_bind_int64(stmt, 5, static_cast<sqlite3_int64>(record.total_bytes));
        sqlite3_bind_int64(stmt, 6, static_cast<sqlite3_int64>(record.downloaded_bytes));
        sqlite3_bind_int64(stmt, 7, static_cast<sqlite3_int64>(record.speed));
        sqlite3_bind_text(stmt, 8, record.error_message.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 9, options_json.dump().c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 10, updated_ts);
        sqlite3_bind_int64(stmt, 11, completed_ts);
        sqlite3_bind_int64(stmt, 12, static_cast<sqlite3_int64>(id));

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        return sqlite3_changes(db_) > 0;
    }

    bool delete_task(TaskId id) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        const char* sql = "DELETE FROM tasks WHERE id = ?;";
        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(id));
        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        return sqlite3_changes(db_) > 0;
    }

    bool task_exists(TaskId id) const {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        const char* sql = "SELECT 1 FROM tasks WHERE id = ?;";
        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            return false;
        }

        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(id));
        bool exists = (sqlite3_step(stmt) == SQLITE_ROW);
        sqlite3_finalize(stmt);

        return exists;
    }

    std::vector<TaskRecord> list_tasks(const TaskQueryOptions& options) const {
        std::lock_guard<std::mutex> lock(mutex_);

        std::vector<TaskRecord> results;
        if (!db_) return results;

        std::ostringstream sql;
        sql << "SELECT id, url, output_path, status, progress, total_bytes, "
            << "downloaded_bytes, speed, error_message, options_json, "
            << "created_at, updated_at, completed_at FROM tasks";

        if (options.status_filter.has_value()) {
            sql << " WHERE status = " << static_cast<int>(*options.status_filter);
        }

        sql << " ORDER BY created_at " << (options.order_by_created_desc ? "DESC" : "ASC");

        if (options.limit > 0) {
            sql << " LIMIT " << options.limit;
            if (options.offset > 0) {
                sql << " OFFSET " << options.offset;
            }
        }

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql.str().c_str(), -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return results;
        }

        while (sqlite3_step(stmt) == SQLITE_ROW) {
            results.push_back(parse_task_record(stmt));
        }

        sqlite3_finalize(stmt);
        return results;
    }

    std::vector<TaskRecord> get_tasks_by_status(TaskStatus status) const {
        TaskQueryOptions options;
        options.status_filter = status;
        return list_tasks(options);
    }

    std::vector<TaskRecord> get_active_tasks() const {
        std::lock_guard<std::mutex> lock(mutex_);

        std::vector<TaskRecord> results;
        if (!db_) return results;

        const char* sql = R"sql(
            SELECT id, url, output_path, status, progress, total_bytes,
                   downloaded_bytes, speed, error_message, options_json,
                   created_at, updated_at, completed_at
            FROM tasks WHERE status IN (?, ?);
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return results;
        }

        sqlite3_bind_int(stmt, 1, static_cast<int>(TaskStatus::Preparing));
        sqlite3_bind_int(stmt, 2, static_cast<int>(TaskStatus::Downloading));

        while (sqlite3_step(stmt) == SQLITE_ROW) {
            results.push_back(parse_task_record(stmt));
        }

        sqlite3_finalize(stmt);
        return results;
    }

    int count_tasks_by_status(TaskStatus status) const {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return 0;

        const char* sql = "SELECT COUNT(*) FROM tasks WHERE status = ?;";
        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            return 0;
        }

        sqlite3_bind_int(stmt, 1, static_cast<int>(status));

        int count = 0;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            count = sqlite3_column_int(stmt, 0);
        }

        sqlite3_finalize(stmt);
        return count;
    }

    int count_all_tasks() const {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return 0;

        const char* sql = "SELECT COUNT(*) FROM tasks;";
        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            return 0;
        }

        int count = 0;
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            count = sqlite3_column_int(stmt, 0);
        }

        sqlite3_finalize(stmt);
        return count;
    }

    std::optional<TaskId> get_max_task_id() const {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return std::nullopt;

        const char* sql = "SELECT MAX(id) FROM tasks;";
        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            return std::nullopt;
        }

        std::optional<TaskId> max_id;
        if (sqlite3_step(stmt) == SQLITE_ROW &&
            sqlite3_column_type(stmt, 0) != SQLITE_NULL) {
            max_id = static_cast<TaskId>(sqlite3_column_int64(stmt, 0));
        }

        sqlite3_finalize(stmt);
        return max_id;
    }

    bool update_progress(TaskId id, Bytes downloaded_bytes, double progress,
                         BytesPerSecond speed, Bytes total_bytes) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        const char* sql = R"sql(
            UPDATE tasks SET downloaded_bytes = ?, progress = ?, speed = ?,
                total_bytes = MAX(total_bytes, ?), updated_at = ?
            WHERE id = ?;
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(downloaded_bytes));
        sqlite3_bind_double(stmt, 2, progress);
        sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(speed));
        sqlite3_bind_int64(stmt, 4, static_cast<sqlite3_int64>(total_bytes));
        sqlite3_bind_int64(stmt, 5, now);
        sqlite3_bind_int64(stmt, 6, static_cast<sqlite3_int64>(id));

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        return sqlite3_changes(db_) > 0;
    }

    bool update_status(TaskId id, TaskStatus status, const std::string& error_message) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        const char* sql = R"sql(
            UPDATE tasks SET status = ?, error_message = ?, updated_at = ?
            WHERE id = ?;
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        sqlite3_bind_int(stmt, 1, static_cast<int>(status));
        sqlite3_bind_text(stmt, 2, error_message.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 3, now);
        sqlite3_bind_int64(stmt, 4, static_cast<sqlite3_int64>(id));

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        return sqlite3_changes(db_) > 0;
    }

    bool mark_completed(TaskId id) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();

        const char* sql = R"sql(
            UPDATE tasks SET status = ?, progress = 1.0, completed_at = ?, updated_at = ?
            WHERE id = ?;
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        sqlite3_bind_int(stmt, 1, static_cast<int>(TaskStatus::Completed));
        sqlite3_bind_int64(stmt, 2, now);
        sqlite3_bind_int64(stmt, 3, now);
        sqlite3_bind_int64(stmt, 4, static_cast<sqlite3_int64>(id));

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        return sqlite3_changes(db_) > 0;
    }

    bool mark_failed(TaskId id, const std::string& error_message) {
        return update_status(id, TaskStatus::Failed, error_message);
    }

    int cleanup_completed_tasks(int retention_days) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return 0;

        auto cutoff = std::chrono::duration_cast<std::chrono::milliseconds>(
            (std::chrono::system_clock::now() - std::chrono::hours(24 * retention_days))
                .time_since_epoch()).count();

        const char* sql = R"sql(
            DELETE FROM tasks
            WHERE status = ? AND completed_at > 0 AND completed_at < ?;
        )sql";

        sqlite3_stmt* stmt = nullptr;
        int rc = sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
        if (rc != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return 0;
        }

        sqlite3_bind_int(stmt, 1, static_cast<int>(TaskStatus::Completed));
        sqlite3_bind_int64(stmt, 2, cutoff);

        rc = sqlite3_step(stmt);
        int deleted = sqlite3_changes(db_);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return 0;
        }

        return deleted;
    }

    bool delete_all_tasks() {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        return exec_sql("DELETE FROM tasks;");
    }

    bool vacuum() {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        return exec_sql("VACUUM;");
    }

    std::string get_db_path() const {
        return config_.db_path;
    }

    std::string get_last_error() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return last_error_;
    }

private:
    /// 建立 schema_meta（若缺），再按 schema_steps() 逐级推进到 SCHEMA_VERSION。
    /// 每一步先执行 DDL、再登记版本；DDL 失败立即返回，库停在已登记的上一个
    /// 版本上，下次启动会从同一步重试（每步 DDL 都要求幂等）。
    bool migrate_schema() {
        if (!exec_sql(CREATE_SCHEMA_META_TABLE)) return false;

        const int current = read_schema_version(db_, last_error_);
        if (current < 0) return false;

        for (const auto& step : schema_steps()) {
            const int target = step.from_version + 1;
            if (target <= current) continue;       // 已应用过，跳过
            if (target > SCHEMA_VERSION) break;    // 程序比库旧，不降级

            if (step.apply && !step.apply(db_)) {
                if (last_error_.empty()) last_error_ = "migration step failed";
                return false;
            }
            if (!record_version(db_, target, step.description, last_error_)) {
                return false;
            }
        }
        return true;
    }

    // ---- Schema introspection ----

public:
    int schema_version() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_) return 0;
        std::string err;
        const int v = read_schema_version(db_, err);
        return v < 0 ? 0 : v;
    }

    std::vector<SchemaMigrationStep> schema_history() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<SchemaMigrationStep> out;
        if (!db_) return out;

        const char* sql =
            "SELECT version, applied_at, description FROM schema_meta ORDER BY version;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return out;
        }
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            SchemaMigrationStep row;
            row.to_version = sqlite3_column_int(stmt, 0);
            row.applied_at = sqlite3_column_int64(stmt, 1);
            row.description = column_text_or_empty(stmt, 2);
            out.push_back(row);
        }
        sqlite3_finalize(stmt);
        return out;
    }

private:

    // ---- P2SP-S3-2 分片位图（§4）----

public:
    std::vector<PullSegmentRow> load_pull_segments(const std::string& task_key) {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<PullSegmentRow> rows;
        if (!db_) return rows;

        const char* sql = R"sql(
            SELECT offset, length, source FROM pull_segments
            WHERE task_id = ? ORDER BY offset;
        )sql";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return rows;
        }
        sqlite3_bind_text(stmt, 1, task_key.c_str(), -1, SQLITE_TRANSIENT);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            PullSegmentRow row;
            row.offset = static_cast<std::uint64_t>(
                sqlite3_column_int64(stmt, 0));
            row.length = static_cast<std::uint64_t>(
                sqlite3_column_int64(stmt, 1));
            const char* src = reinterpret_cast<const char*>(
                sqlite3_column_text(stmt, 2));
            if (src) row.source = src;
            rows.push_back(std::move(row));
        }
        sqlite3_finalize(stmt);
        return rows;
    }

    bool upsert_pull_segment(const std::string& task_key,
                             std::uint64_t offset, std::uint64_t length,
                             const std::string& source) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_) return false;

        const char* sql = R"sql(
            INSERT INTO pull_segments (task_id, offset, length, state, source)
            VALUES (?, ?, ?, 2, ?)
            ON CONFLICT(task_id, offset) DO UPDATE SET
                length = excluded.length,
                source = excluded.source;
        )sql";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_text(stmt, 1, task_key.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(offset));
        sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(length));
        sqlite3_bind_text(stmt, 4, source.c_str(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        if (!ok) last_error_ = sqlite3_errmsg(db_);
        sqlite3_finalize(stmt);
        return ok;
    }

    bool clear_pull_segments(const std::string& task_key) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_) return false;
        const char* sql = "DELETE FROM pull_segments WHERE task_id = ?;";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }
        sqlite3_bind_text(stmt, 1, task_key.c_str(), -1, SQLITE_TRANSIENT);
        const bool ok = sqlite3_step(stmt) == SQLITE_DONE;
        if (!ok) last_error_ = sqlite3_errmsg(db_);
        sqlite3_finalize(stmt);
        return ok;
    }

    bool exec_sql(const char* sql) {
        char* err_msg = nullptr;
        int rc = sqlite3_exec(db_, sql, nullptr, nullptr, &err_msg);
        if (rc != SQLITE_OK) {
            last_error_ = err_msg ? err_msg : "Unknown error";
            sqlite3_free(err_msg);
            return false;
        }
        return true;
    }

    /// 读 TEXT 列；NULL 列返回空串而非把 nullptr 塞给 std::string（会崩）。
    /// 可空列如 output_path / url 只要有一行为 NULL 就会走这条路。
    static const char* column_text_or_empty(sqlite3_stmt* stmt, int col) {
        const char* p = reinterpret_cast<const char*>(sqlite3_column_text(stmt, col));
        return p ? p : "";
    }

    TaskRecord parse_task_record(sqlite3_stmt* stmt) const {
        TaskRecord record;

        record.id = static_cast<TaskId>(sqlite3_column_int64(stmt, 0));
        record.url = column_text_or_empty(stmt, 1);
        record.output_path = column_text_or_empty(stmt, 2);
        record.status = static_cast<TaskStatus>(sqlite3_column_int(stmt, 3));
        record.progress = sqlite3_column_double(stmt, 4);
        record.total_bytes = static_cast<Bytes>(sqlite3_column_int64(stmt, 5));
        record.downloaded_bytes = static_cast<Bytes>(sqlite3_column_int64(stmt, 6));
        record.speed = static_cast<BytesPerSecond>(sqlite3_column_int64(stmt, 7));

        const char* err = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 8));
        if (err) record.error_message = err;

        // Parse options JSON
        const char* opts_json = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 9));
        if (opts_json) {
            try {
                auto json = nlohmann::json::parse(opts_json);
                record.options = deserialize_options(json);
            } catch (const std::exception& e) {
                FALCON_LOG_WARN_STREAM("Failed to parse options JSON: " << e.what());
            }
        }

        auto created_ts = sqlite3_column_int64(stmt, 10);
        auto updated_ts = sqlite3_column_int64(stmt, 11);
        auto completed_ts = sqlite3_column_int64(stmt, 12);

        record.created_at = std::chrono::system_clock::time_point(
            std::chrono::milliseconds(created_ts));
        record.updated_at = std::chrono::system_clock::time_point(
            std::chrono::milliseconds(updated_ts));

        if (completed_ts > 0) {
            record.completed_at = std::chrono::system_clock::time_point(
                std::chrono::milliseconds(completed_ts));
        }

        return record;
    }

    nlohmann::json serialize_options(const DownloadOptions& opts) const {
        nlohmann::json j;

        j["max_connections"] = opts.max_connections;
        j["timeout_seconds"] = opts.timeout_seconds;
        j["max_retries"] = opts.max_retries;
        j["retry_delay_seconds"] = opts.retry_delay_seconds;
        j["output_directory"] = opts.output_directory;
        j["output_filename"] = opts.output_filename;
        j["speed_limit"] = opts.speed_limit;
        j["resume_enabled"] = opts.resume_enabled;
        j["user_agent"] = opts.user_agent;
        j["proxy"] = opts.proxy;
        j["proxy_type"] = opts.proxy_type;
        j["proxy_username"] = opts.proxy_username;
        j["proxy_password"] = opts.proxy_password;
        j["verify_ssl"] = opts.verify_ssl;
        j["referer"] = opts.referer;
        j["cookie_file"] = opts.cookie_file;
        j["cookie_jar"] = opts.cookie_jar;
        j["min_segment_size"] = opts.min_segment_size;
        j["adaptive_segment_sizing"] = opts.adaptive_segment_sizing;
        j["progress_interval_ms"] = opts.progress_interval_ms;
        j["create_directory"] = opts.create_directory;
        j["overwrite_existing"] = opts.overwrite_existing;
        j["auto_file_renaming"] = opts.auto_file_renaming;
        j["conditional_get"] = opts.conditional_get;
        j["file_allocation"] = opts.file_allocation;

        if (!opts.headers.empty()) {
            j["headers"] = opts.headers;
        }

        // P2SP 共享三态（§16.5）：缺省空串不落列——旧档回读零变化
        if (!opts.p2sp_share.empty()) {
            j["p2sp_share"] = opts.p2sp_share;
        }

        // P2SP S3-1 multi-source pull switch: persisted only when explicitly
        // enabled (default false writes no key — old records round-trip
        // byte-identical); probe timeout persisted only when non-default.
        if (opts.pull_multi_source) {
            j["pull_multi_source"] = true;
        }
        if (!opts.expected_sha256.empty()) {
            j["expected_sha256"] = opts.expected_sha256;
        }
        if (opts.pull_probe_timeout_ms != 3000) {
            j["pull_probe_timeout_ms"] = opts.pull_probe_timeout_ms;
        }

        return j;
    }

    DownloadOptions deserialize_options(const nlohmann::json& j) const {
        DownloadOptions opts;

        if (j.contains("max_connections")) opts.max_connections = j["max_connections"];
        if (j.contains("timeout_seconds")) opts.timeout_seconds = j["timeout_seconds"];
        if (j.contains("max_retries")) opts.max_retries = j["max_retries"];
        if (j.contains("retry_delay_seconds")) opts.retry_delay_seconds = j["retry_delay_seconds"];
        if (j.contains("output_directory")) opts.output_directory = j["output_directory"].get<std::string>();
        if (j.contains("output_filename")) opts.output_filename = j["output_filename"].get<std::string>();
        if (j.contains("speed_limit")) opts.speed_limit = j["speed_limit"];
        if (j.contains("resume_enabled")) opts.resume_enabled = j["resume_enabled"];
        if (j.contains("user_agent")) opts.user_agent = j["user_agent"].get<std::string>();
        if (j.contains("proxy")) opts.proxy = j["proxy"].get<std::string>();
        if (j.contains("proxy_type")) opts.proxy_type = j["proxy_type"].get<std::string>();
        if (j.contains("proxy_username")) opts.proxy_username = j["proxy_username"].get<std::string>();
        if (j.contains("proxy_password")) opts.proxy_password = j["proxy_password"].get<std::string>();
        if (j.contains("verify_ssl")) opts.verify_ssl = j["verify_ssl"];
        if (j.contains("referer")) opts.referer = j["referer"].get<std::string>();
        if (j.contains("cookie_file")) opts.cookie_file = j["cookie_file"].get<std::string>();
        if (j.contains("cookie_jar")) opts.cookie_jar = j["cookie_jar"].get<std::string>();
        if (j.contains("min_segment_size")) opts.min_segment_size = j["min_segment_size"];
        if (j.contains("adaptive_segment_sizing")) opts.adaptive_segment_sizing = j["adaptive_segment_sizing"];
        if (j.contains("progress_interval_ms")) opts.progress_interval_ms = j["progress_interval_ms"];
        if (j.contains("create_directory")) opts.create_directory = j["create_directory"];
        if (j.contains("overwrite_existing")) opts.overwrite_existing = j["overwrite_existing"];
        if (j.contains("auto_file_renaming")) opts.auto_file_renaming = j["auto_file_renaming"];
        if (j.contains("conditional_get")) opts.conditional_get = j["conditional_get"];
        if (j.contains("file_allocation")) opts.file_allocation = j["file_allocation"];

        if (j.contains("headers")) {
            for (auto& [k, v] : j["headers"].items()) {
                opts.headers[k] = v.get<std::string>();
            }
        }

        if (j.contains("p2sp_share") && j["p2sp_share"].is_string()) {
            opts.p2sp_share = j["p2sp_share"].get<std::string>();
        }

        // P2SP S3-1 multi-source switch + probe timeout readback (missing
        // keys keep the defaults — old options_json without these keys
        // deserializes byte-identical to pre-upgrade behavior).
        if (j.contains("pull_multi_source") && j["pull_multi_source"].is_boolean()) {
            opts.pull_multi_source = j["pull_multi_source"].get<bool>();
        }
        if (j.contains("expected_sha256") && j["expected_sha256"].is_string()) {
            opts.expected_sha256 = j["expected_sha256"].get<std::string>();
        }
        if (j.contains("pull_probe_timeout_ms") && j["pull_probe_timeout_ms"].is_number()) {
            opts.pull_probe_timeout_ms = j["pull_probe_timeout_ms"];
        }

        return opts;
    }

    void close() {
        // 仅在已持锁的 initialize 流程与析构中调用——自身再加锁会与
        // initialize 的锁形成非递归死锁（损坏库建表失败时曾致 daemon
        // 启动永久挂死）
        if (db_) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
    }

    TaskStorageConfig config_;
    sqlite3* db_;
    mutable std::mutex mutex_;
    mutable std::string last_error_;
};

// TaskStorage implementation - forward to Impl

TaskStorage::TaskStorage(const TaskStorageConfig& config)
    : impl_(std::make_unique<Impl>(config)) {}

TaskStorage::~TaskStorage() = default;

TaskStorage::TaskStorage(TaskStorage&&) noexcept = default;
TaskStorage& TaskStorage::operator=(TaskStorage&&) noexcept = default;

bool TaskStorage::initialize() { return impl_->initialize(); }
bool TaskStorage::is_ready() const { return impl_->is_ready(); }

TaskId TaskStorage::create_task(const TaskRecord& record) { return impl_->create_task(record); }
std::optional<TaskRecord> TaskStorage::get_task(TaskId id) const { return impl_->get_task(id); }
bool TaskStorage::update_task(TaskId id, const TaskRecord& record) { return impl_->update_task(id, record); }
bool TaskStorage::delete_task(TaskId id) { return impl_->delete_task(id); }
bool TaskStorage::task_exists(TaskId id) const { return impl_->task_exists(id); }

std::vector<TaskRecord> TaskStorage::list_tasks(const TaskQueryOptions& options) const {
    return impl_->list_tasks(options);
}

std::vector<TaskRecord> TaskStorage::get_tasks_by_status(TaskStatus status) const {
    return impl_->get_tasks_by_status(status);
}

std::vector<TaskRecord> TaskStorage::get_active_tasks() const {
    return impl_->get_active_tasks();
}

int TaskStorage::count_tasks_by_status(TaskStatus status) const {
    return impl_->count_tasks_by_status(status);
}

int TaskStorage::count_all_tasks() const { return impl_->count_all_tasks(); }

std::optional<TaskId> TaskStorage::get_max_task_id() const {
    return impl_->get_max_task_id();
}

bool TaskStorage::update_progress(TaskId id, Bytes downloaded_bytes, double progress,
                                  BytesPerSecond speed, Bytes total_bytes) {
    return impl_->update_progress(id, downloaded_bytes, progress, speed, total_bytes);
}

bool TaskStorage::update_status(TaskId id, TaskStatus status, const std::string& error_message) {
    return impl_->update_status(id, status, error_message);
}

bool TaskStorage::mark_completed(TaskId id) { return impl_->mark_completed(id); }
bool TaskStorage::mark_failed(TaskId id, const std::string& error_message) {
    return impl_->mark_failed(id, error_message);
}

std::vector<PullSegmentRow> TaskStorage::load_pull_segments(
    const std::string& task_key) {
    return impl_->load_pull_segments(task_key);
}

bool TaskStorage::upsert_pull_segment(const std::string& task_key,
                                     std::uint64_t offset, std::uint64_t length,
                                     const std::string& source) {
    return impl_->upsert_pull_segment(task_key, offset, length, source);
}

bool TaskStorage::clear_pull_segments(const std::string& task_key) {
    return impl_->clear_pull_segments(task_key);
}

int TaskStorage::cleanup_completed_tasks(int retention_days) {
    return impl_->cleanup_completed_tasks(retention_days);
}

bool TaskStorage::delete_all_tasks() { return impl_->delete_all_tasks(); }
bool TaskStorage::vacuum() { return impl_->vacuum(); }

std::string TaskStorage::get_db_path() const { return impl_->get_db_path(); }
std::string TaskStorage::get_last_error() const { return impl_->get_last_error(); }

int TaskStorage::get_schema_version() const { return impl_->schema_version(); }
std::vector<SchemaMigrationStep> TaskStorage::schema_migrations() const {
    return impl_->schema_history();
}

} // namespace falcon::daemon
