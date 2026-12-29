#include "task_checkpoint_conformance.hpp"

#include "storage/task_storage.hpp"

#include <sqlite3.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <vector>

namespace {

std::filesystem::path checkpoint_temp_db() {
    static std::uint64_t counter = 0;
    const auto now = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return std::filesystem::temp_directory_path() /
           ("falcon_checkpoint_sqlite_" + std::to_string(now) + "_" +
            std::to_string(++counter) + ".db");
}

bool exec_sql(sqlite3* db, const char* sql) {
    char* err = nullptr;
    const bool ok = sqlite3_exec(db, sql, nullptr, nullptr, &err) == SQLITE_OK;
    sqlite3_free(err);
    return ok;
}

class SqliteCheckpointMedium final : public falcon::test::CheckpointMedium {
public:
    SqliteCheckpointMedium() : path_(checkpoint_temp_db()) {}

    ~SqliteCheckpointMedium() override {
        for (const auto suffix : {"", "-wal", "-shm", ".credentials.db"}) {
            std::error_code ec;
            std::filesystem::remove(std::string(path_.string()) + suffix, ec);
        }
    }

    int legacy_version() const override { return 1; }
    falcon::TaskStatus legacy_active_status_after_restore() const override {
        return falcon::TaskStatus::Downloading;
    }

    bool write_legacy(int version,
                      const std::vector<falcon::test::CheckpointSample>& records) override {
        sqlite3* db = nullptr;
        if (sqlite3_open(path_.string().c_str(), &db) != SQLITE_OK) {
            if (db) sqlite3_close(db);
            return false;
        }
        // Baseline v1 schema: no generation/revision/run_requested/priority.
        bool ok = exec_sql(db, R"sql(
            CREATE TABLE tasks (
                id INTEGER PRIMARY KEY, url TEXT NOT NULL, output_path TEXT,
                status INTEGER NOT NULL DEFAULT 0, progress REAL NOT NULL DEFAULT 0.0,
                total_bytes INTEGER NOT NULL DEFAULT 0,
                downloaded_bytes INTEGER NOT NULL DEFAULT 0,
                speed INTEGER NOT NULL DEFAULT 0, error_message TEXT,
                options_json TEXT, created_at INTEGER NOT NULL,
                updated_at INTEGER NOT NULL, completed_at INTEGER
            );
            CREATE TABLE schema_meta (
                version INTEGER NOT NULL, applied_at INTEGER NOT NULL,
                description TEXT NOT NULL, PRIMARY KEY (version)
            );
        )sql");
        const std::string meta = "INSERT INTO schema_meta VALUES (" +
                                 std::to_string(version) +
                                 ", 0, 'legacy baseline');";
        ok = ok && exec_sql(db, meta.c_str());
        for (const auto& row : records) {
            sqlite3_stmt* stmt = nullptr;
            if (sqlite3_prepare_v2(db,
                    "INSERT INTO tasks (id, url, output_path, status, progress, "
                    "total_bytes, downloaded_bytes, speed, error_message, options_json, "
                    "created_at, updated_at, completed_at) "
                    "VALUES (?1,?2,?3,?4,0.0,?5,?6,?7,?8,'{}',?9,?9,0);",
                    -1, &stmt, nullptr) != SQLITE_OK) {
                ok = false;
                break;
            }
            sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(row.id));
            sqlite3_bind_text(stmt, 2, row.url.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(stmt, 3, row.output_path.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int(stmt, 4, static_cast<int>(row.status));
            sqlite3_bind_int64(stmt, 5, static_cast<sqlite3_int64>(row.total_bytes));
            sqlite3_bind_int64(stmt, 6, static_cast<sqlite3_int64>(row.downloaded_bytes));
            sqlite3_bind_int64(stmt, 7, static_cast<sqlite3_int64>(row.speed));
            sqlite3_bind_text(stmt, 8, row.error_message.c_str(), -1, SQLITE_TRANSIENT);
            sqlite3_bind_int64(stmt, 9, 1000);
            ok = ok && sqlite3_step(stmt) == SQLITE_DONE;
            sqlite3_finalize(stmt);
            if (!ok) break;
        }
        sqlite3_close(db);
        return ok;
    }

    bool write_current(
        const std::vector<falcon::test::CheckpointSample>& records) override {
        falcon::daemon::TaskStorage storage(config());
        if (!storage.initialize()) return false;
        for (const auto& row : records) {
            falcon::daemon::TaskRecord record;
            record.id = row.id;
            record.url = row.url;
            record.output_path = row.output_path;
            record.status = row.status;
            record.downloaded_bytes = row.downloaded_bytes;
            record.total_bytes = row.total_bytes;
            record.speed = row.speed;
            record.error_message = row.error_message;
            record.priority = row.priority;
            if (storage.create_task(record) != row.id) return false;
        }
        return true;
    }

    bool corrupt_middle_record() override {
        sqlite3* db = nullptr;
        if (sqlite3_open(path_.string().c_str(), &db) != SQLITE_OK) {
            if (db) sqlite3_close(db);
            return false;
        }
        const bool ok = exec_sql(db,
            "UPDATE tasks SET options_json='{corrupted', priority=99 WHERE id=2;");
        sqlite3_close(db);
        return ok;
    }

    std::vector<falcon::test::CheckpointSample> load() override {
        falcon::daemon::TaskStorage storage(config());
        if (!storage.initialize()) return {};
        std::vector<falcon::test::CheckpointSample> out;
        for (const auto& row : storage.list_tasks()) {
            out.push_back({row.id, row.url, row.output_path, row.status,
                           row.downloaded_bytes, row.total_bytes, row.speed,
                           row.error_message, row.priority});
        }
        std::sort(out.begin(), out.end(),
                  [](const auto& a, const auto& b) { return a.id < b.id; });
        return out;
    }

private:
    falcon::daemon::TaskStorageConfig config() const {
        falcon::daemon::TaskStorageConfig cfg;
        cfg.db_path = path_.string();
        cfg.enable_wal_mode = false;
        return cfg;
    }

    std::filesystem::path path_;
};

} // namespace

FALCON_REGISTER_CHECKPOINT_CONFORMANCE(SqliteCheckpointConformanceTest,
                                       new SqliteCheckpointMedium())
