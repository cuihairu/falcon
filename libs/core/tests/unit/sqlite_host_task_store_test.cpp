/**
 * @file sqlite_host_task_store_test.cpp
 * @brief MOB-005 optional SQLite backend persistence and v1->v2 migration
 */

#include <falcon/host_task_store.hpp>
#include <falcon/sqlite_host_task_store.hpp>

#include <gtest/gtest.h>

#include <sqlite3.h>

#include <atomic>
#include <filesystem>
#include <chrono>
#include <string>

namespace falcon {
namespace {

struct TempDb {
    std::filesystem::path path;
    explicit TempDb(const std::string& name)
        : path(std::filesystem::temp_directory_path() /
               ("mob005-" + name + "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()) + ".sqlite")) {}
    ~TempDb() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + "-wal", ec);
        std::filesystem::remove(path.string() + "-shm", ec);
    }

private:
    static std::uint64_t next_id() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }
};

HostTaskRecord make_record(TaskId id, TaskStatus status, bool run_requested,
                           std::uint64_t bytes, TaskGeneration gen = 2,
                           std::uint64_t rev = 3) {
    HostTaskRecord record;
    record.checkpoint.task_id = id;
    record.checkpoint.url = "https://example.invalid/f.bin";
    record.checkpoint.output_path = "C:/downloads/f.bin";
    record.checkpoint.status = status;
    record.checkpoint.downloaded_bytes = bytes;
    record.checkpoint.total_bytes = 4096;
    record.run_requested = run_requested;
    record.generation = gen;
    record.revision = rev;
    return record;
}

TEST(SqliteHostTaskStoreTest, FreshV2DatabaseSurvivesReopen) {
    TempDb tmp("fresh");
    std::string error;
    {
        SqliteHostTaskStore store(tmp.path, error);
        ASSERT_TRUE(error.empty()) << error;
        EXPECT_EQ(store.migration_note(), "fresh_v2");
        EXPECT_EQ(store.schema_version(), kHostTaskSchemaVersion);
        EXPECT_STREQ(store.backend_name(), "sqlite");
        ASSERT_TRUE(store.save(
            make_record(1, TaskStatus::Downloading, true, 2048), error)) << error;
        ASSERT_TRUE(store.flush_durable(error)) << error;
    }
    SqliteHostTaskStore reopened(tmp.path, error);
    ASSERT_TRUE(error.empty()) << error;
    EXPECT_EQ(reopened.migration_note(), "already_v2");
    std::vector<HostTaskRecord> loaded;
    ASSERT_TRUE(reopened.load(loaded, error)) << error;
    ASSERT_EQ(loaded.size(), 1u);
    EXPECT_EQ(loaded[0].checkpoint.downloaded_bytes, 2048u);
    EXPECT_TRUE(loaded[0].run_requested);
    const auto outcome = HostTaskRecovery::recover(reopened, true, true);
    ASSERT_EQ(outcome.decisions.size(), 1u);
    EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::Start);
}

TEST(SqliteHostTaskStoreTest, LegacyV1TableMigratesWithoutLosingPauseIntent) {
    TempDb tmp("legacy");
    {
        sqlite3* raw = nullptr;
        ASSERT_EQ(sqlite3_open(tmp.path.string().c_str(), &raw), SQLITE_OK);
        const char* v1_schema =
            "CREATE TABLE host_tasks ("
            "task_id INTEGER PRIMARY KEY, url TEXT NOT NULL, "
            "output_path TEXT NOT NULL, status INTEGER NOT NULL, "
            "downloaded_bytes INTEGER NOT NULL, total_bytes INTEGER NOT NULL, "
            "speed INTEGER NOT NULL, error_message TEXT NOT NULL, "
            "priority INTEGER NOT NULL, run_requested INTEGER NOT NULL, "
            "schema_version INTEGER NOT NULL);";
        char* msg = nullptr;
        ASSERT_EQ(sqlite3_exec(raw, v1_schema, nullptr, nullptr, &msg), SQLITE_OK)
            << (msg ? msg : "");
        sqlite3_free(msg);
        const char* v1_row =
            "INSERT INTO host_tasks VALUES (2, 'https://example.invalid/v1', "
            "'C:/downloads/v1', 3, 777, 4096, 0, '', 2, 1, 1);";
        ASSERT_EQ(sqlite3_exec(raw, v1_row, nullptr, nullptr, &msg), SQLITE_OK)
            << (msg ? msg : "");
        sqlite3_free(msg);
        ASSERT_EQ(sqlite3_exec(raw, "PRAGMA user_version = 1;", nullptr,
                               nullptr, &msg), SQLITE_OK);
        sqlite3_free(msg);
        sqlite3_close(raw);
    }
    std::string error;
    {
        SqliteHostTaskStore migrated(tmp.path, error);
        ASSERT_TRUE(error.empty()) << error;
        EXPECT_EQ(migrated.migration_note(), "v1_to_v2");
        EXPECT_EQ(migrated.schema_version(), kHostTaskSchemaVersion);
        std::vector<HostTaskRecord> loaded;
        ASSERT_TRUE(migrated.load(loaded, error)) << error;
        ASSERT_EQ(loaded.size(), 1u);
        EXPECT_EQ(loaded[0].schema_version, kHostTaskSchemaVersion);
        EXPECT_EQ(loaded[0].checkpoint.downloaded_bytes, 777u);
        EXPECT_TRUE(loaded[0].user_paused);
        EXPECT_GE(loaded[0].generation, 1u);
        EXPECT_GE(loaded[0].revision, 1u);
        const auto outcome = HostTaskRecovery::recover(migrated, true, true);
        ASSERT_EQ(outcome.decisions.size(), 1u);
        EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::ResumePaused);
        EXPECT_EQ(outcome.decisions[0].reason_code, "paused_intent_preserved");
        ASSERT_TRUE(migrated.flush_durable(error)) << error;
    }
    SqliteHostTaskStore reopened(tmp.path, error);
    ASSERT_TRUE(error.empty()) << error;
    EXPECT_EQ(reopened.migration_note(), "already_v2");
}

TEST(SqliteHostTaskStoreTest, StaleCheckpointRejectedAndTerminalNotRestarted) {
    TempDb tmp("stale-terminal");
    std::string error;
    SqliteHostTaskStore store(tmp.path, error);
    ASSERT_TRUE(error.empty()) << error;
    auto active = make_record(3, TaskStatus::Downloading, true, 100, 2, 3);
    ASSERT_TRUE(store.save(active, error)) << error;
    auto stale = active;
    stale.generation = 1;
    stale.revision = 99;
    EXPECT_FALSE(store.save(stale, error));
    EXPECT_EQ(error, "stale_checkpoint");
    auto terminal = make_record(3, TaskStatus::Completed, true, 4096, 2, 4);
    ASSERT_TRUE(store.save(terminal, error)) << error;
    ASSERT_TRUE(store.save(make_record(4, TaskStatus::Paused, false, 50, 1, 1), error)) << error;
    const auto outcome = HostTaskRecovery::recover(store, true, true);
    ASSERT_EQ(outcome.decisions.size(), 2u);
    EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::RestoreTerminal);
    EXPECT_EQ(outcome.decisions[1].action, HostRecoveryAction::ResumePaused);
}

TEST(SqliteHostTaskStoreTest, EraseAndFlushAreConsistentAcrossReopen) {
    TempDb tmp("erase");
    std::string error;
    {
        SqliteHostTaskStore store(tmp.path, error);
        ASSERT_TRUE(error.empty()) << error;
        ASSERT_TRUE(store.save(make_record(5, TaskStatus::Pending, false, 0), error)) << error;
        ASSERT_TRUE(store.flush_durable(error)) << error;
        ASSERT_TRUE(store.erase(5, error)) << error;
        ASSERT_TRUE(store.flush_durable(error)) << error;
    }
    SqliteHostTaskStore reopened(tmp.path, error);
    ASSERT_TRUE(error.empty()) << error;
    std::vector<HostTaskRecord> loaded;
    ASSERT_TRUE(reopened.load(loaded, error)) << error;
    EXPECT_TRUE(loaded.empty());
}

} // namespace
} // namespace falcon
