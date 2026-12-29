/**
 * @file sqlite_host_task_store.hpp
 * @brief MOB-005 optional SQLite backend for daemon-independent task recovery
 *
 * Built only when FALCON_ENABLE_HOST_SQLITE=ON and SQLite3 is available;
 * otherwise the core library has no SQLite dependency. Uses WAL mode and
 * schema v2 with generation/revision/user_paused columns, and migrates legacy
 * v1 tables in a transaction without losing checkpoint bytes or pause intent.
 */
#pragma once

#include <falcon/host_task_store.hpp>

#include <filesystem>
#include <string>

struct sqlite3;

namespace falcon {

class SqliteHostTaskStore final : public IHostTaskStore {
public:
    explicit SqliteHostTaskStore(const std::filesystem::path& path,
                                 std::string& error);
    ~SqliteHostTaskStore() override;
    SqliteHostTaskStore(const SqliteHostTaskStore&) = delete;
    SqliteHostTaskStore& operator=(const SqliteHostTaskStore&) = delete;

    [[nodiscard]] const char* backend_name() const noexcept override {
        return "sqlite";
    }
    bool load(std::vector<HostTaskRecord>& out, std::string& error) override;
    bool save(const HostTaskRecord& record, std::string& error) override;
    bool erase(TaskId task_id, std::string& error) override;
    bool flush_durable(std::string& error) override;
    [[nodiscard]] const std::string& migration_note() const noexcept {
        return migration_note_;
    }
    [[nodiscard]] int schema_version() const noexcept { return schema_version_; }

private:
    bool exec(const char* sql, std::string& error);
    bool migrate(std::string& error);

    sqlite3* db_ = nullptr;
    int schema_version_ = 0;
    std::string migration_note_;
};

} // namespace falcon
