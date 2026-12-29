/**
 * @file task_storage.cpp
 * @brief SQLite-based task persistence implementation
 * @author Falcon Team
 * @date 2025-12-28
 */

#include "task_storage.hpp"
#include "task_credential_store.hpp"
#include <falcon/logger.hpp>
#include <falcon/task_checkpoint.hpp>

#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <mutex>
#include <array>
#include <cstring>
#include <stdexcept>
#include <sstream>
#include <iomanip>
#include <cstdint>
#include <chrono>
#include <functional>

namespace falcon::daemon {

// SQL schema version — the version this binary migrates a database TO.
// Bump together with a new trailing entry in schema_steps().
constexpr int SCHEMA_VERSION = TaskStorage::schema_version;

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
        {1, "task generation, revision and queued run intent",
         [](sqlite3* db) {
             std::string err;
             return exec_on(db, "ALTER TABLE tasks ADD COLUMN generation INTEGER NOT NULL DEFAULT 0;"
                                "ALTER TABLE tasks ADD COLUMN revision INTEGER NOT NULL DEFAULT 0;"
                                "ALTER TABLE tasks ADD COLUMN run_requested INTEGER NOT NULL DEFAULT 0;",
                            err);
         }},
        {2, "durable output rename and move intents",
         [](sqlite3* db) {
             std::string err;
             return exec_on(db, R"sql(
                 CREATE TABLE IF NOT EXISTS task_file_operations (
                     task_id INTEGER PRIMARY KEY, source TEXT NOT NULL,
                     target TEXT NOT NULL, size INTEGER NOT NULL);
                 CREATE TRIGGER IF NOT EXISTS protect_pending_output
                 BEFORE DELETE ON tasks WHEN EXISTS (
                     SELECT 1 FROM task_file_operations WHERE task_id=OLD.id)
                 BEGIN SELECT RAISE(ABORT,'unresolved output operation'); END;
             )sql", err);
         }},
        {3, "stable task list indexes for history and waiting pages",
         [](sqlite3* db) {
             std::string err;
             return exec_on(db, R"sql(
                 CREATE INDEX IF NOT EXISTS idx_tasks_stopped ON tasks(created_at DESC, id DESC)
                     WHERE status IN (4,5,6);
                 CREATE INDEX IF NOT EXISTS idx_tasks_waiting ON tasks(created_at DESC, id DESC)
                     WHERE status IN (0,3);
             )sql", err);
         }},
        {4, "shared checkpoint priority field (ARCH-024)",
         [](sqlite3* db) {
             std::string err;
             return exec_on(db,
                 "ALTER TABLE tasks ADD COLUMN priority INTEGER NOT NULL DEFAULT 1;", err);
         }},
    };
    return steps;
}

/**
 * @brief Implementation class (PIMPL pattern)
 */
class TaskStorage::Impl {
public:
    explicit Impl(const TaskStorageConfig& config) : config_(config), db_(nullptr) {
        std::string cred_path = config.credential_store_path;
        if (cred_path.empty() && config.db_path != ":memory:") {
            cred_path = config.db_path + ".credentials.db";
        }
        credentials_ = std::make_shared<TaskCredentialStore>(std::move(cred_path));
    }

    ~Impl() {
        close();
    }

    // Each serialized option owns fresh references. Discard them if writing
    // the task fails, and retire the previous ones only after SQLite commits.
    struct PendingCredentials {
        TaskCredentialStore& store;
        std::vector<std::string> refs;

        std::string add(const std::string& kind, const std::string& owner,
                        const std::string& value) {
            auto ref = store.store(kind, owner, value);
            if (!ref.empty()) refs.push_back(ref);
            return ref;
        }
        ~PendingCredentials() {
            for (const auto& ref : refs) store.erase(ref);
        }
    };

    // Temporary triggers capture exactly the rows affected by bulk deletions.
    // Rollback also rolls back the queue. Never resolve a secret to delete it.
    bool track_retired_credentials() {
        return exec_sql(R"sql(
            CREATE TEMP TABLE retired_options (options_json TEXT);
            CREATE TEMP TRIGGER retire_deleted AFTER DELETE ON main.tasks
            WHEN OLD.options_json LIKE '%cred:%'
            BEGIN INSERT INTO retired_options VALUES(OLD.options_json); END;
            CREATE TEMP TRIGGER retire_updated AFTER UPDATE OF options_json ON main.tasks
            WHEN OLD.options_json LIKE '%cred:%' AND OLD.options_json IS NOT NEW.options_json
            BEGIN INSERT INTO retired_options VALUES(OLD.options_json); END;
        )sql");
    }

    void release_retired_credentials() {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, "SELECT options_json FROM retired_options", -1,
                               &stmt, nullptr) != SQLITE_OK) return;
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            const auto* raw = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
            if (!raw) continue;
            const auto options = nlohmann::json::parse(raw, nullptr, false);
            if (!options.is_object()) continue;
            auto erase = [this](const nlohmann::json& ref) {
                if (ref.is_string()) credentials_->erase(ref.get<std::string>());
            };
            auto proxy = options.find(TaskCredentialStore::kProxyPasswordRefField);
            if (proxy != options.end()) erase(*proxy);
            auto headers = options.find(TaskCredentialStore::kHeaderRefsField);
            if (headers != options.end() && headers->is_object())
                for (const auto& ref : *headers) erase(ref);
        }
        if (rc == SQLITE_DONE) exec_sql("DELETE FROM retired_options");
    }

    /// Migrate plaintext secrets from legacy `options_json` into the
    /// controlled store. Idempotent: only rows still carrying plaintext or
    /// unregistered headers are rewritten.
    bool migrate_credentials() {
        constexpr const char* kSelect = R"sql(
            SELECT id, options_json FROM tasks
             WHERE options_json IS NOT NULL
               AND (options_json LIKE '%proxy_password%' OR options_json LIKE '%headers%');
        )sql";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, kSelect, -1, &stmt, nullptr) != SQLITE_OK) return false;
        struct LegacyRow {
            TaskId id;
            std::string raw;
        };
        std::vector<LegacyRow> rows;
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
            if (text) rows.push_back({static_cast<TaskId>(sqlite3_column_int64(stmt, 0)),
                                      std::string(text, static_cast<std::size_t>(sqlite3_column_bytes(stmt, 1)))});
        }
        sqlite3_finalize(stmt);

        for (const auto& row : rows) {
            auto options = nlohmann::json::parse(row.raw, nullptr, false);
            if (options.is_discarded() || !options.is_object()) continue;
            PendingCredentials pending{*credentials_, {}};
            bool changed = false;
            if (options.contains("proxy_password") && options["proxy_password"].is_string()) {
                const auto password = options["proxy_password"].get<std::string>();
                options.erase("proxy_password");
                if (!password.empty()) {
                    const std::string owner = options.value("proxy_username", std::string{});
                    const auto ref = pending.add("proxy_password", owner, password);
                    if (ref.empty()) return false;
                    options["proxy_password_ref"] = ref;
                }
                changed = true;
            }
            if (options.contains("headers") && options["headers"].is_object()) {
                nlohmann::json safe = nlohmann::json::object();
                nlohmann::json refs = nlohmann::json::object();
                for (auto it = options["headers"].begin(); it != options["headers"].end(); ++it) {
                    if (TaskCredentialStore::is_sensitive_header(it.key()) && it.value().is_string()) {
                        const auto ref = pending.add("header", it.key(),
                                                             it.value().get<std::string>());
                        if (ref.empty()) return false;
                        refs[it.key()] = ref;
                    } else {
                        safe[it.key()] = it.value();
                    }
                }
                options.erase("headers");
                if (!safe.empty()) options["headers"] = safe;
                if (!refs.empty()) options["header_refs"] = refs;
                changed = true;
            }
            if (!changed) continue;
            sqlite3_stmt* upd = nullptr;
            const auto dumped = options.dump();
            if (sqlite3_prepare_v2(db_, "UPDATE tasks SET options_json=? WHERE id=?;", -1,
                                   &upd, nullptr) != SQLITE_OK) return false;
            sqlite3_bind_text(upd, 1, dumped.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(upd, 2, static_cast<sqlite3_int64>(row.id));
            const int rc = sqlite3_step(upd);
            sqlite3_finalize(upd);
            if (rc != SQLITE_DONE) return false;
            pending.refs.clear();
        }
        return true;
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

        // The connection is serialized by mutex_. The hook records only
        // invalidations, never data. A rolled-back write can therefore cause
        // an extra read, but cannot leak an uncommitted version.
        sqlite3_update_hook(db_, [](void* ctx, int, const char*, const char* table,
                                     sqlite3_int64 id) {
            if (std::strcmp(table, "tasks") != 0) return;
            auto& self = *static_cast<Impl*>(ctx);
            self.changes_[self.cursor_++ % self.changes_.size()] = static_cast<TaskId>(id);
        }, this);
        if (sqlite3_create_function(db_, "falcon_visible", 1, SQLITE_UTF8, this,
                [](sqlite3_context* c, int, sqlite3_value** args) {
                    auto& self = *static_cast<Impl*>(sqlite3_user_data(c));
                    ++self.candidates_;
                    const auto id = static_cast<TaskId>(sqlite3_value_int64(args[0]));
                    sqlite3_result_int(c, self.excluded_.count(id) ? 0 : 1);
                }, nullptr, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            close();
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

        // Credentials are stored separately from task rows so options_json
        // never carries plaintext secrets. Migration must succeed before the
        // storage is marked ready.
        if (!credentials_->initialize() || !migrate_credentials() || !track_retired_credentials()) {
            close();
            return false;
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
        PendingCredentials pending{*credentials_, {}};
        std::string options_json;
        try {
            options_json = serialize_options(record.options, pending).dump();
        } catch (const std::exception& e) {
            last_error_ = e.what();
            return INVALID_TASK_ID;
        }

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
                               created_at, updated_at, completed_at, generation, revision, run_requested,
                               priority)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
        )sql"
            : R"sql(
            INSERT INTO tasks (url, output_path, status, progress, total_bytes,
                               downloaded_bytes, speed, error_message, options_json,
                               created_at, updated_at, completed_at, generation, revision, run_requested,
                               priority)
            VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?);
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
        sqlite3_bind_text(stmt, bind_index++, options_json.c_str(), -1, SQLITE_TRANSIENT);
        // 三个时间戳必须走递增的 bind_index——显式 id 变体比自增变体多占一个
        // 参数位，固定下标会把 created_ts 绑到 options_json 上、completed_at
        // （第 13 个占位符）完全漏绑成 NULL（重启后 completedAt 字段丢失）。
        sqlite3_bind_int64(stmt, bind_index++, created_ts);
        sqlite3_bind_int64(stmt, bind_index++, updated_ts);
        sqlite3_bind_int64(stmt, bind_index++, record.completed_at.has_value() ?
            std::chrono::duration_cast<std::chrono::milliseconds>(
                record.completed_at->time_since_epoch()).count() : 0);

        sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(record.generation));
        sqlite3_bind_int64(stmt, bind_index++, static_cast<sqlite3_int64>(record.revision));
        sqlite3_bind_int(stmt, bind_index++, record.run_requested);
        sqlite3_bind_int(stmt, bind_index++,
                         static_cast<int>(falcon::recover_checkpoint_priority(
                             static_cast<int>(record.priority))));
        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return INVALID_TASK_ID;
        }

        pending.refs.clear();
        TaskId id = static_cast<TaskId>(sqlite3_last_insert_rowid(db_));
        return id;
    }

    std::optional<TaskRecord> get_task(TaskId id) const {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return std::nullopt;

        const char* sql = R"sql(
            SELECT id, url, output_path, status, progress, total_bytes,
                   downloaded_bytes, speed, error_message, options_json,
                   created_at, updated_at, completed_at, generation, revision, run_requested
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
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            result = parse_task_record(stmt);
        }

        return result;
    }

    bool update_task(TaskId id, const TaskRecord& record) {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        PendingCredentials pending{*credentials_, {}};
        std::string options_json;
        try {
            options_json = serialize_options(record.options, pending).dump();
        } catch (const std::exception& e) {
            last_error_ = e.what();
            return false;
        }

        auto updated_ts = std::chrono::duration_cast<std::chrono::milliseconds>(
            record.updated_at.time_since_epoch()).count();
        auto completed_ts = record.completed_at.has_value() ?
            std::chrono::duration_cast<std::chrono::milliseconds>(
                record.completed_at->time_since_epoch()).count() : 0;

        const char* sql = R"sql(
            UPDATE tasks SET
                url = ?, output_path = ?, status = ?, progress = ?,
                total_bytes = ?, downloaded_bytes = ?, speed = ?,
                error_message = ?, options_json = ?, updated_at = ?, completed_at = ?,
                priority = ?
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
        sqlite3_bind_text(stmt, 9, options_json.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 10, updated_ts);
        sqlite3_bind_int64(stmt, 11, completed_ts);
        sqlite3_bind_int(stmt, 12,
                         static_cast<int>(falcon::recover_checkpoint_priority(
                             static_cast<int>(record.priority))));
        sqlite3_bind_int64(stmt, 13, static_cast<sqlite3_int64>(id));

        rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);

        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }

        if (!sqlite3_changes(db_)) return false;
        pending.refs.clear();
        release_retired_credentials();
        return true;
    }

    bool begin_file_change(const FileChange& change) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_ || change.source.empty() || change.target.empty() ||
            change.source == change.target) return false;
        return change_row(R"sql(
            INSERT INTO task_file_operations(task_id,source,target,size)
            SELECT id,?2,?3,?4 FROM tasks WHERE id=?1 AND output_path=?2 AND status=?5
        )sql", change);
    }

    bool finish_file_change(const FileChange& change, bool moved) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_ || !exec_sql("BEGIN IMMEDIATE")) return false;
        if ((!moved || change_row(R"sql(
                UPDATE tasks SET output_path=?3, revision=revision+1,
                    updated_at=CAST(strftime('%s','now') AS INTEGER)*1000
                WHERE id=?1 AND output_path=?2 AND status=?5
            )sql", change)) && change_row(R"sql(
                DELETE FROM task_file_operations WHERE task_id=?1 AND
                    source=?2 AND target=?3 AND size=?4
            )sql", change) && exec_sql("COMMIT")) return true;
        sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr);
        return false;
    }

    std::vector<FileChange> pending_file_changes() {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<FileChange> changes;
        sqlite3_stmt* stmt = nullptr;
        if (!db_ || sqlite3_prepare_v2(db_,
                "SELECT task_id,source,target,size FROM task_file_operations ORDER BY task_id",
                -1, &stmt, nullptr) != SQLITE_OK) {
            throw std::runtime_error("Unable to read task file operation journal");
        }
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) {
            changes.push_back({static_cast<TaskId>(sqlite3_column_int64(stmt, 0)),
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1)),
                reinterpret_cast<const char*>(sqlite3_column_text(stmt, 2)),
                static_cast<Bytes>(sqlite3_column_int64(stmt, 3))});
        }
        if (rc != SQLITE_DONE) throw std::runtime_error("Incomplete task file operation journal");
        return changes;
    }

private:
    bool change_row(const char* sql, const FileChange& change) {
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return false;
        }
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(change.id));
        sqlite3_bind_text(stmt, 2, change.source.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_text(stmt, 3, change.target.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 4, static_cast<sqlite3_int64>(change.size));
        if (sqlite3_bind_parameter_count(stmt) >= 5)
            sqlite3_bind_int(stmt, 5, static_cast<int>(TaskStatus::Completed));
        const int rc = sqlite3_step(stmt);
        if (rc == SQLITE_DONE && sqlite3_changes(db_) == 1) return true;
        last_error_ = rc == SQLITE_DONE ? "Stale file operation" : sqlite3_errmsg(db_);
        return false;
    }

public:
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

        if (!sqlite3_changes(db_)) return false;
        release_retired_credentials();
        return true;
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

    Changes changes_since(std::uint64_t cursor) const {
        std::lock_guard<std::mutex> lock(mutex_);
        Changes out;
        out.cursor = cursor_;
        if (cursor > cursor_ || cursor_ - cursor > changes_.size()) {
            out.gap = true;
            return out;
        }
        for (; cursor < cursor_; ++cursor) out.ids.push_back(changes_[cursor % changes_.size()]);
        return out;
    }

    bool clear_finished() {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_ || !exec_sql("DELETE FROM tasks WHERE status IN (4,5,6)")) return false;
        release_retired_credentials();
        return true;
    }

    std::map<TaskStatus, std::size_t> count_by_status(
        const std::unordered_set<TaskId>& excluded) const {
        std::lock_guard<std::mutex> lock(mutex_);
        excluded_ = excluded;
        std::map<TaskStatus, std::size_t> counts;
        const char* sql = excluded.empty()
            ? "SELECT status, count(*) FROM tasks GROUP BY status"
            : "SELECT status, count(*) FROM tasks WHERE falcon_visible(id) GROUP BY status";
        sqlite3_stmt* stmt = nullptr;
        if (!db_ || sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK)
            throw std::runtime_error("Cannot query task counts");
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW)
            counts[static_cast<TaskStatus>(sqlite3_column_int(stmt, 0))] =
                static_cast<std::size_t>(sqlite3_column_int64(stmt, 1));
        if (rc != SQLITE_DONE) throw std::runtime_error("Incomplete task counts");
        return counts;
    }

    std::vector<TaskRecord> list_tasks(const TaskQueryOptions& options) const {
        std::lock_guard<std::mutex> lock(mutex_);
        std::vector<TaskRecord> results;
        if (!db_) {
            if (options.require_complete) throw std::runtime_error("Task database unavailable");
            return results;
        }
        candidates_ = 0;
        excluded_ = options.exclude_ids;
        std::ostringstream sql;
        sql << "SELECT id,url,output_path,status,progress,total_bytes,"
            << "downloaded_bytes,speed,error_message,"
            << (options.include_options ? "options_json" : "NULL")
            << ",created_at,updated_at,completed_at,generation,revision,run_requested,priority"
            << " FROM tasks";
        // SQLite can otherwise choose idx_tasks_status and sort all matching
        // rows into a temporary B-tree even for LIMIT 1. Match the exact
        // partial-index predicates from the v4 migration.
        if (!options.after_id && config_.auto_create_tables) {
            if (options.statuses == std::vector<TaskStatus>{
                    TaskStatus::Completed, TaskStatus::Failed, TaskStatus::Cancelled})
                sql << " INDEXED BY idx_tasks_stopped";
            else if (options.statuses == std::vector<TaskStatus>{TaskStatus::Pending, TaskStatus::Paused})
                sql << " INDEXED BY idx_tasks_waiting";
        }
        sql << " WHERE 1";
        if (options.status_filter) sql << " AND status=" << static_cast<int>(*options.status_filter);
        if (!options.statuses.empty()) {
            sql << " AND status IN (";
            bool first = true;
            for (const auto status : options.statuses) {
                if (!first) sql << ',';
                sql << static_cast<int>(status);
                first = false;
            }
            sql << ')';
        }
        if (options.after_id) sql << " AND id>" << *options.after_id;
        if (!options.keyword.empty())
            sql << " AND (instr(lower(url),lower(?1)) OR instr(lower(output_path),lower(?1)))";
        if (!excluded_.empty() || options.metrics) sql << " AND falcon_visible(id)";
        if (options.after_id) sql << " ORDER BY id ASC";
        else sql << (options.order_by_created_desc ? " ORDER BY created_at DESC,id DESC"
                                                   : " ORDER BY created_at ASC,id ASC");
        if (options.limit > 0) sql << " LIMIT " << options.limit;
        else if (options.offset > 0) sql << " LIMIT -1";
        if (options.offset > 0) sql << " OFFSET " << options.offset;
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql.str().c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            if (options.require_complete) throw std::runtime_error("Cannot prepare task list");
            return {};
        }
        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        if (!options.keyword.empty())
            sqlite3_bind_text(stmt, 1, options.keyword.c_str(), -1, SQLITE_TRANSIENT);
        int rc;
        while ((rc = sqlite3_step(stmt)) == SQLITE_ROW) results.push_back(parse_task_record(stmt));
        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            if (options.require_complete) throw std::runtime_error("Incomplete task list");
            return {};
        }
        if (options.metrics) *options.metrics = {candidates_, results.size(),
            sqlite3_stmt_status(stmt, SQLITE_STMTSTATUS_VM_STEP, 0)};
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
                   created_at, updated_at, completed_at, generation, revision, run_requested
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

        std::unique_ptr<sqlite3_stmt, decltype(&sqlite3_finalize)> guard(stmt, sqlite3_finalize);
        while (sqlite3_step(stmt) == SQLITE_ROW) {
            results.push_back(parse_task_record(stmt));
        }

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

    CommitResult commit_checkpoint(const TaskSnapshot& view) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!db_ || view.generation > INT64_MAX || view.revision > INT64_MAX ||
            static_cast<int>(view.status) < falcon::kCheckpointStatusMin ||
            static_cast<int>(view.status) > falcon::kCheckpointStatusMax) {
            last_error_ = "Invalid checkpoint version or unavailable database";
            return CommitResult::Failed;
        }
        // Do not replace path/options here. A file operation may already have
        // committed a rename while a terminal observation was in flight.
        // Ordering uses the shared (generation, revision) checkpoint rule.
        constexpr auto sql = R"sql(
            UPDATE tasks SET generation=?1, revision=?2, status=?3, progress=?4,
                downloaded_bytes=?5, total_bytes=?6, speed=?7, error_message=?8,
                updated_at=?9, completed_at=?10, run_requested=?11
            WHERE id=?12 AND (generation < ?1 OR (generation=?1 AND revision < ?2))
        )sql";
        sqlite3_stmt* stmt = nullptr;
        if (sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return CommitResult::Failed;
        }
        const auto now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        const bool complete = view.status == TaskStatus::Completed;
        const bool run = view.status == TaskStatus::Pending ||
                         view.status == TaskStatus::Downloading ||
                         view.status == TaskStatus::Preparing;
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(view.generation));
        sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(view.revision));
        sqlite3_bind_int(stmt, 3, static_cast<int>(view.status));
        sqlite3_bind_double(stmt, 4, complete ? 1.0 : view.progress);
        sqlite3_bind_int64(stmt, 5, static_cast<sqlite3_int64>(view.downloaded_bytes));
        sqlite3_bind_int64(stmt, 6, static_cast<sqlite3_int64>(view.total_bytes));
        sqlite3_bind_int64(stmt, 7, static_cast<sqlite3_int64>(view.speed));
        sqlite3_bind_text(stmt, 8, view.error_message.c_str(), -1, SQLITE_TRANSIENT);
        sqlite3_bind_int64(stmt, 9, now);
        sqlite3_bind_int64(stmt, 10, complete ? now : 0);
        sqlite3_bind_int(stmt, 11, run);
        sqlite3_bind_int64(stmt, 12, static_cast<sqlite3_int64>(view.key.task_id));
        const auto rc = sqlite3_step(stmt);
        sqlite3_finalize(stmt);
        if (rc != SQLITE_DONE) {
            last_error_ = sqlite3_errmsg(db_);
            return CommitResult::Failed;
        }
        if (sqlite3_changes(db_) != 0) return CommitResult::Applied;
        if (sqlite3_prepare_v2(db_, "SELECT generation, revision FROM tasks WHERE id=?",
                               -1, &stmt, nullptr) != SQLITE_OK) {
            last_error_ = sqlite3_errmsg(db_);
            return CommitResult::Failed;
        }
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(view.key.task_id));
        const auto found = sqlite3_step(stmt);
        const auto generation = found == SQLITE_ROW ? sqlite3_column_int64(stmt, 0) : 0;
        const auto revision = found == SQLITE_ROW ? sqlite3_column_int64(stmt, 1) : 0;
        sqlite3_finalize(stmt);
        if (found == SQLITE_DONE) return CommitResult::Missing;
        if (found == SQLITE_ROW &&
            !falcon::checkpoint_is_newer(
                view.generation, view.revision,
                static_cast<falcon::TaskGeneration>(
                    generation < 0 ? 0 : generation),
                static_cast<std::uint64_t>(revision < 0 ? 0 : revision))) {
            return CommitResult::Superseded;
        }
        last_error_ = "Checkpoint rejected by storage";
        return CommitResult::Failed;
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

        release_retired_credentials();
        return deleted;
    }

    bool delete_all_tasks() {
        std::lock_guard<std::mutex> lock(mutex_);

        if (!db_) return false;

        if (!exec_sql("DELETE FROM tasks;")) return false;
        release_retired_credentials();
        return true;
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

            if (!exec_sql("BEGIN IMMEDIATE;")) return false;
            if ((step.apply && !step.apply(db_)) ||
                !record_version(db_, target, step.description, last_error_) ||
                !exec_sql("COMMIT;")) {
                if (last_error_.empty()) last_error_ = sqlite3_errmsg(db_);
                sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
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

        record.generation = static_cast<TaskGeneration>(sqlite3_column_int64(stmt, 13));
        record.revision = static_cast<std::uint64_t>(sqlite3_column_int64(stmt, 14));
        record.run_requested = sqlite3_column_int(stmt, 15) != 0;
        record.priority = falcon::recover_checkpoint_priority(
            sqlite3_column_int(stmt, 16));

        // Parse options JSON
        const char* opts_json = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 9));
        if (opts_json) {
            try {
                auto json = nlohmann::json::parse(opts_json);
                record.options = deserialize_options(json);
            } catch (const MissingTaskCredential&) {
                throw;  // Surface revocable credential failures to the caller.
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

    nlohmann::json serialize_options(const DownloadOptions& opts, PendingCredentials& pending) const {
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
        if (!opts.proxy_password.empty()) {
            const auto ref = pending.add("proxy_password", opts.proxy_username,
                                                 opts.proxy_password);
            if (ref.empty()) throw std::runtime_error("Failed to store task proxy credential");
            j[TaskCredentialStore::kProxyPasswordRefField] = ref;
        } else {
            j["proxy_password"] = "";
        }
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
            nlohmann::json safe_headers = nlohmann::json::object();
            nlohmann::json header_refs = nlohmann::json::object();
            for (const auto& [name, value] : opts.headers) {
                if (TaskCredentialStore::is_sensitive_header(name)) {
                    const auto ref = pending.add("header", name, value);
                    if (ref.empty()) throw std::runtime_error("Failed to store task header credential");
                    header_refs[name] = ref;
                } else {
                    safe_headers[name] = value;
                }
            }
            if (!safe_headers.empty()) j["headers"] = safe_headers;
            if (!header_refs.empty()) j[TaskCredentialStore::kHeaderRefsField] = header_refs;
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
        if (j.contains(TaskCredentialStore::kProxyPasswordRefField)) {
            const auto ref = j[TaskCredentialStore::kProxyPasswordRefField].get<std::string>();
            auto secret = credentials_->load(ref);
            if (!secret) throw MissingTaskCredential(ref, "proxy_password");
            opts.proxy_password = std::move(*secret);
        } else if (j.contains("proxy_password")) {
            opts.proxy_password = j["proxy_password"].get<std::string>();
        }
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
        if (j.contains(TaskCredentialStore::kHeaderRefsField)) {
            for (auto& [k, v] : j[TaskCredentialStore::kHeaderRefsField].items()) {
                const auto ref = v.get<std::string>();
                auto secret = credentials_->load(ref);
                if (!secret) throw MissingTaskCredential(ref, "header:" + k);
                opts.headers[k] = std::move(*secret);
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
        if (credentials_) credentials_->close();
    }

    std::array<TaskId, 8192> changes_{};
    std::uint64_t cursor_ = 0;
    mutable std::unordered_set<TaskId> excluded_;
    mutable std::size_t candidates_ = 0;
    TaskStorageConfig config_;
    sqlite3* db_;
    std::shared_ptr<TaskCredentialStore> credentials_;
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
std::shared_ptr<TaskCredentialStore> TaskStorage::credential_store() const {
    return impl_->credentials_;
}

TaskId TaskStorage::create_task(const TaskRecord& record) { return impl_->create_task(record); }
std::optional<TaskRecord> TaskStorage::get_task(TaskId id) const { return impl_->get_task(id); }
bool TaskStorage::update_task(TaskId id, const TaskRecord& record) { return impl_->update_task(id, record); }
bool TaskStorage::begin_file_change(const FileChange& change) {
    return impl_->begin_file_change(change);
}

bool TaskStorage::finish_file_change(const FileChange& change, bool moved) {
    return impl_->finish_file_change(change, moved);
}

std::vector<TaskStorage::FileChange> TaskStorage::pending_file_changes() const {
    return impl_->pending_file_changes();
}

bool TaskStorage::delete_task(TaskId id) { return impl_->delete_task(id); }
bool TaskStorage::task_exists(TaskId id) const { return impl_->task_exists(id); }

TaskStorage::Changes TaskStorage::changes_since(std::uint64_t cursor) const {
    return impl_->changes_since(cursor);
}

std::map<TaskStatus, std::size_t> TaskStorage::count_by_status(
    const std::unordered_set<TaskId>& exclude_ids) const {
    return impl_->count_by_status(exclude_ids);
}

bool TaskStorage::clear_finished() { return impl_->clear_finished(); }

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

TaskStorage::CommitResult TaskStorage::commit_checkpoint(const TaskSnapshot& snapshot) {
    return impl_->commit_checkpoint(snapshot);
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
