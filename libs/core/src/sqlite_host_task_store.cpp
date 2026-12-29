/**
 * @file sqlite_host_task_store.cpp
 * @brief MOB-005 SQLite host task persistence with v1 -> v2 migration
 */

#include <falcon/sqlite_host_task_store.hpp>

#include <sqlite3.h>

#include <cstdint>
#include <utility>

namespace falcon {

namespace {

struct Statement {
    sqlite3_stmt* ptr = nullptr;
    ~Statement() {
        if (ptr != nullptr) sqlite3_finalize(ptr);
    }
};

std::string db_error(sqlite3* db, const char* fallback) {
    if (db == nullptr) return fallback;
    const char* text = sqlite3_errmsg(db);
    return text != nullptr ? std::string(text) : std::string(fallback);
}

bool table_exists(sqlite3* db, const char* name, bool& exists) {
    Statement stmt;
    if (sqlite3_prepare_v2(db,
                           "SELECT 1 FROM sqlite_master WHERE type='table' AND name=?",
                           -1, &stmt.ptr, nullptr) != SQLITE_OK) {
        return false;
    }
    sqlite3_bind_text(stmt.ptr, 1, name, -1, SQLITE_TRANSIENT);
    exists = (sqlite3_step(stmt.ptr) == SQLITE_ROW);
    return true;
}

bool column_exists(sqlite3* db, const char* table, const char* column,
                   bool& exists) {
    Statement stmt;
    if (sqlite3_prepare_v2(db, "PRAGMA table_info(host_tasks)", -1,
                           &stmt.ptr, nullptr) != SQLITE_OK) {
        return false;
    }
    exists = false;
    while (sqlite3_step(stmt.ptr) == SQLITE_ROW) {
        const char* name = reinterpret_cast<const char*>(
            sqlite3_column_text(stmt.ptr, 1));
        if (name != nullptr && std::string(name) == column) {
            exists = true;
            return true;
        }
    }
    (void)table;
    return true;
}

bool bind_record(sqlite3_stmt* stmt, const HostTaskRecord& record) {
    const auto& c = record.checkpoint;
    int index = 1;
    if (sqlite3_bind_int64(stmt, index++,
                           static_cast<sqlite3_int64>(c.task_id)) != SQLITE_OK ||
        sqlite3_bind_text(stmt, index++, c.url.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_bind_text(stmt, index++, c.output_path.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_bind_int(stmt, index++, static_cast<int>(c.status)) != SQLITE_OK ||
        sqlite3_bind_int64(stmt, index++, static_cast<sqlite3_int64>(c.downloaded_bytes)) != SQLITE_OK ||
        sqlite3_bind_int64(stmt, index++, static_cast<sqlite3_int64>(c.total_bytes)) != SQLITE_OK ||
        sqlite3_bind_int64(stmt, index++, static_cast<sqlite3_int64>(c.speed)) != SQLITE_OK ||
        sqlite3_bind_text(stmt, index++, c.error_message.c_str(), -1, SQLITE_TRANSIENT) != SQLITE_OK ||
        sqlite3_bind_int(stmt, index++, static_cast<int>(c.priority)) != SQLITE_OK ||
        sqlite3_bind_int64(stmt, index++, static_cast<sqlite3_int64>(record.generation)) != SQLITE_OK ||
        sqlite3_bind_int64(stmt, index++, static_cast<sqlite3_int64>(record.revision)) != SQLITE_OK ||
        sqlite3_bind_int(stmt, index++, record.run_requested ? 1 : 0) != SQLITE_OK ||
        sqlite3_bind_int(stmt, index++, record.user_paused ? 1 : 0) != SQLITE_OK ||
        sqlite3_bind_int(stmt, index++, kHostTaskSchemaVersion) != SQLITE_OK) {
        return false;
    }
    return true;
}

} // namespace

SqliteHostTaskStore::SqliteHostTaskStore(const std::filesystem::path& path,
                                         std::string& error)
    : migration_note_("fresh_v2") {
    if (path.empty()) {
        error = "empty_sqlite_path";
        return;
    }
    if (sqlite3_open(path.string().c_str(), &db_) != SQLITE_OK) {
        error = db_error(db_, "sqlite3_open_failed");
        if (db_ != nullptr) {
            sqlite3_close(db_);
            db_ = nullptr;
        }
        return;
    }
    if (!exec("PRAGMA journal_mode=WAL; PRAGMA synchronous=FULL;", error)) return;
    if (!migrate(error)) return;
    error.clear();
}

SqliteHostTaskStore::~SqliteHostTaskStore() {
    if (db_ != nullptr) sqlite3_close(db_);
}

bool SqliteHostTaskStore::exec(const char* sql, std::string& error) {
    char* message = nullptr;
    if (sqlite3_exec(db_, sql, nullptr, nullptr, &message) != SQLITE_OK) {
        error = message != nullptr ? message : db_error(db_, "sqlite_exec_failed");
        sqlite3_free(message);
        return false;
    }
    error.clear();
    return true;
}

bool SqliteHostTaskStore::migrate(std::string& error) {
    Statement version_stmt;
    if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1,
                           &version_stmt.ptr, nullptr) != SQLITE_OK) {
        error = db_error(db_, "read_user_version_failed");
        return false;
    }
    schema_version_ = sqlite3_step(version_stmt.ptr) == SQLITE_ROW
                          ? sqlite3_column_int(version_stmt.ptr, 0)
                          : 0;
    if (schema_version_ > kHostTaskSchemaVersion) {
        error = "unsupported_schema_version";
        return false;
    }
    bool exists = false;
    if (!table_exists(db_, "host_tasks", exists)) {
        error = db_error(db_, "table_lookup_failed");
        return false;
    }
    if (!exists) {
        if (!exec("CREATE TABLE host_tasks ("
                  "task_id INTEGER PRIMARY KEY, url TEXT NOT NULL, "
                  "output_path TEXT NOT NULL, status INTEGER NOT NULL, "
                  "downloaded_bytes INTEGER NOT NULL, total_bytes INTEGER NOT NULL, "
                  "speed INTEGER NOT NULL, error_message TEXT NOT NULL, "
                  "priority INTEGER NOT NULL, generation INTEGER NOT NULL, "
                  "revision INTEGER NOT NULL, run_requested INTEGER NOT NULL, "
                  "user_paused INTEGER NOT NULL, schema_version INTEGER NOT NULL);",
                  error)) {
            return false;
        }
        schema_version_ = kHostTaskSchemaVersion;
        migration_note_ = "fresh_v2";
        return exec("PRAGMA user_version = 2;", error);
    }
    if (schema_version_ < kHostTaskSchemaVersion) {
        bool has_generation = false, has_revision = false, has_user_paused = false;
        if (!column_exists(db_, "host_tasks", "generation", has_generation) ||
            !column_exists(db_, "host_tasks", "revision", has_revision) ||
            !column_exists(db_, "host_tasks", "user_paused", has_user_paused)) {
            error = db_error(db_, "schema_inspect_failed");
            return false;
        }
        if (!exec("BEGIN IMMEDIATE;", error)) return false;
        if (!has_generation &&
            !exec("ALTER TABLE host_tasks ADD COLUMN generation INTEGER NOT NULL DEFAULT 1;",
                  error)) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        if (!has_revision &&
            !exec("ALTER TABLE host_tasks ADD COLUMN revision INTEGER NOT NULL DEFAULT 1;",
                  error)) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        if (!has_user_paused &&
            !exec("ALTER TABLE host_tasks ADD COLUMN user_paused INTEGER NOT NULL DEFAULT 0;",
                  error)) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        // Legacy status 3 == TaskStatus::Paused.
        if (!exec("UPDATE host_tasks SET user_paused = 1 WHERE status = 3;", error) ||
            !exec("UPDATE host_tasks SET schema_version = 2;", error) ||
            !exec("PRAGMA user_version = 2;", error) ||
            !exec("COMMIT;", error)) {
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
        schema_version_ = kHostTaskSchemaVersion;
        migration_note_ = "v1_to_v2";
        return true;
    }
    migration_note_ = "already_v2";
    return true;
}

bool SqliteHostTaskStore::load(std::vector<HostTaskRecord>& out,
                               std::string& error) {
    out.clear();
    if (db_ == nullptr) {
        error = "sqlite_not_open";
        return false;
    }
    Statement stmt;
    if (sqlite3_prepare_v2(db_,
                           "SELECT task_id, url, output_path, status, "
                           "downloaded_bytes, total_bytes, speed, error_message, "
                           "priority, generation, revision, run_requested, "
                           "user_paused, schema_version FROM host_tasks",
                           -1, &stmt.ptr, nullptr) != SQLITE_OK) {
        error = db_error(db_, "load_prepare_failed");
        return false;
    }
    while (sqlite3_step(stmt.ptr) == SQLITE_ROW) {
        HostTaskRecord record;
        auto text = [&](int col) {
            const unsigned char* value = sqlite3_column_text(stmt.ptr, col);
            return value != nullptr
                       ? std::string(reinterpret_cast<const char*>(value))
                       : std::string();
        };
        record.checkpoint.task_id =
            static_cast<TaskId>(sqlite3_column_int64(stmt.ptr, 0));
        record.checkpoint.url = text(1);
        record.checkpoint.output_path = text(2);
        const int raw_status = sqlite3_column_int(stmt.ptr, 3);
        // Unlike file-state restore, SQLite preserves active statuses on load;
        // HostTaskRecovery degrades them only when run_requested is false.
        record.checkpoint.status =
            (raw_status >= kCheckpointStatusMin && raw_status <= kCheckpointStatusMax)
                ? static_cast<TaskStatus>(raw_status)
                : TaskStatus::Pending;
        record.checkpoint.downloaded_bytes =
            static_cast<Bytes>(sqlite3_column_int64(stmt.ptr, 4));
        record.checkpoint.total_bytes =
            static_cast<Bytes>(sqlite3_column_int64(stmt.ptr, 5));
        record.checkpoint.speed =
            static_cast<BytesPerSecond>(sqlite3_column_int64(stmt.ptr, 6));
        record.checkpoint.error_message = text(7);
        record.checkpoint.priority = recover_checkpoint_priority(
            sqlite3_column_int(stmt.ptr, 8));
        record.generation =
            static_cast<TaskGeneration>(sqlite3_column_int64(stmt.ptr, 9));
        record.revision =
            static_cast<std::uint64_t>(sqlite3_column_int64(stmt.ptr, 10));
        record.run_requested = sqlite3_column_int(stmt.ptr, 11) != 0;
        record.user_paused = sqlite3_column_int(stmt.ptr, 12) != 0;
        record.schema_version = sqlite3_column_int(stmt.ptr, 13);
        out.push_back(std::move(record));
    }
    error.clear();
    return true;
}

bool SqliteHostTaskStore::save(const HostTaskRecord& record,
                               std::string& error) {
    if (db_ == nullptr) {
        error = "sqlite_not_open";
        return false;
    }
    if (!exec("BEGIN IMMEDIATE;", error)) return false;
    Statement existing;
    if (sqlite3_prepare_v2(db_,
                           "SELECT generation, revision FROM host_tasks WHERE task_id=?",
                           -1, &existing.ptr, nullptr) != SQLITE_OK) {
        error = db_error(db_, "save_prepare_failed");
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    sqlite3_bind_int64(existing.ptr, 1,
                       static_cast<sqlite3_int64>(record.checkpoint.task_id));
    if (sqlite3_step(existing.ptr) == SQLITE_ROW) {
        HostTaskRecord old;
        old.generation = static_cast<TaskGeneration>(
            sqlite3_column_int64(existing.ptr, 0));
        old.revision = static_cast<std::uint64_t>(
            sqlite3_column_int64(existing.ptr, 1));
        if (!host_task_is_newer(record, old)) {
            error = "stale_checkpoint";
            sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
            return false;
        }
    }
    Statement insert;
    if (sqlite3_prepare_v2(db_,
                           "INSERT OR REPLACE INTO host_tasks VALUES "
                           "(?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                           -1, &insert.ptr, nullptr) != SQLITE_OK ||
        !bind_record(insert.ptr, record) ||
        sqlite3_step(insert.ptr) != SQLITE_DONE) {
        error = db_error(db_, "save_failed");
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    if (!exec("COMMIT;", error)) {
        sqlite3_exec(db_, "ROLLBACK;", nullptr, nullptr, nullptr);
        return false;
    }
    return true;
}

bool SqliteHostTaskStore::erase(TaskId task_id, std::string& error) {
    if (db_ == nullptr) {
        error = "sqlite_not_open";
        return false;
    }
    Statement stmt;
    if (sqlite3_prepare_v2(db_, "DELETE FROM host_tasks WHERE task_id=?", -1,
                           &stmt.ptr, nullptr) != SQLITE_OK) {
        error = db_error(db_, "erase_prepare_failed");
        return false;
    }
    sqlite3_bind_int64(stmt.ptr, 1, static_cast<sqlite3_int64>(task_id));
    if (sqlite3_step(stmt.ptr) != SQLITE_DONE) {
        error = db_error(db_, "erase_failed");
        return false;
    }
    error.clear();
    return true;
}

bool SqliteHostTaskStore::flush_durable(std::string& error) {
    if (db_ == nullptr) {
        error = "sqlite_not_open";
        return false;
    }
    Statement stmt;
    if (sqlite3_prepare_v2(db_, "PRAGMA wal_checkpoint(TRUNCATE)", -1,
                           &stmt.ptr, nullptr) != SQLITE_OK) {
        error = db_error(db_, "wal_checkpoint_failed");
        return false;
    }
    const int rc = sqlite3_step(stmt.ptr);
    if (rc != SQLITE_ROW || sqlite3_column_int(stmt.ptr, 0) != 0) {
        error = "wal_checkpoint_busy";
        return false;
    }
    error.clear();
    return true;
}

} // namespace falcon
