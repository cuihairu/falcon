/**
 * @file task_credential_store_test.cpp
 * @brief ARCH-022: task option credentials live in a controlled store by ref.
 */

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include "storage/task_credential_store.hpp"
#include "storage/task_storage.hpp"

#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>

namespace fs = std::filesystem;
using json = nlohmann::json;
using falcon::daemon::MissingTaskCredential;
using falcon::daemon::TaskCredentialStore;
using falcon::daemon::TaskRecord;
using falcon::daemon::TaskStorage;
using falcon::daemon::TaskStorageConfig;

namespace {

struct TempDir {
    fs::path path = fs::temp_directory_path() /
        ("falcon-cred-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()) +
         "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
    TempDir() { fs::create_directories(path); }
    ~TempDir() { std::error_code ec; fs::remove_all(path, ec); }
};

std::string raw_options_json(const fs::path& db_path, falcon::TaskId id) {
    sqlite3* db = nullptr;
    if (sqlite3_open(db_path.string().c_str(), &db) != SQLITE_OK) {
        if (db) sqlite3_close(db);
        return {};
    }
    std::string result;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db, "SELECT options_json FROM tasks WHERE id=?;", -1,
                           &stmt, nullptr) == SQLITE_OK) {
        sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(id));
        if (sqlite3_step(stmt) == SQLITE_ROW) {
            const auto* text = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 0));
            if (text) result.assign(text, static_cast<std::size_t>(sqlite3_column_bytes(stmt, 0)));
        }
        sqlite3_finalize(stmt);
    }
    sqlite3_close(db);
    return result;
}

void insert_legacy_row(const fs::path& db_path, const std::string& options) {
    sqlite3* db = nullptr;
    ASSERT_EQ(sqlite3_open(db_path.string().c_str(), &db), SQLITE_OK);
    sqlite3_stmt* stmt = nullptr;
    ASSERT_EQ(sqlite3_prepare_v2(db,
        "INSERT INTO tasks(id,url,output_path,status,created_at,updated_at,options_json) "
        "VALUES(4242,'test://legacy','/tmp/legacy.bin',0,1,1,?);", -1, &stmt, nullptr), SQLITE_OK);
    sqlite3_bind_text(stmt, 1, options.c_str(), -1, SQLITE_TRANSIENT);
    ASSERT_EQ(sqlite3_step(stmt), SQLITE_DONE);
    sqlite3_finalize(stmt);
    sqlite3_close(db);
}

TaskRecord make_record(const std::string& password, const std::string& auth) {
    TaskRecord record;
    record.url = "test://credential";
    record.output_path = "/tmp/credential.bin";
    record.options.proxy_username = "proxy-user";
    record.options.proxy_password = password;
    record.options.headers["Authorization"] = auth;
    record.options.headers["X-Trace-Id"] = "keep-visible";
    return record;
}

} // namespace

TEST(TaskCredentialStoreTest, RetiresOnlySecretsOfCommittedChanges) {
    TempDir dir;
    TaskStorageConfig config;
    config.db_path = (dir.path / "tasks.db").string();
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());
    auto record = make_record("first", "Bearer A");
    record.id = 17;
    ASSERT_EQ(storage.create_task(record), 17u);
    EXPECT_EQ(storage.create_task(record), falcon::INVALID_TASK_ID);
    EXPECT_EQ(storage.credential_store()->size(), 2u);
    record.options.proxy_password = "second";
    ASSERT_TRUE(storage.update_task(17, record));
    EXPECT_EQ(storage.credential_store()->size(), 2u);
    EXPECT_EQ(storage.get_task(17)->options.proxy_password, "second");
    ASSERT_TRUE(storage.delete_task(17));
    EXPECT_EQ(storage.credential_store()->size(), 0u);
    record.status = falcon::TaskStatus::Completed;
    ASSERT_EQ(storage.create_task(record), 17u);
    ASSERT_TRUE(storage.clear_finished());
    EXPECT_EQ(storage.credential_store()->size(), 0u);
}

TEST(TaskCredentialStoreTest, NewTaskStoresCredentialsByReference) {
    TempDir dir;
    const auto db_path = dir.path / "tasks.db";
    TaskStorageConfig config;
    config.db_path = db_path.string();
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());

    const std::string password = "FICTIONAL-PROXY-SECRET-9f3a";
    const std::string token = "Bearer FICTIONAL-TOKEN-7c2b";
    const auto id = storage.create_task(make_record(password, token));
    ASSERT_NE(id, falcon::INVALID_TASK_ID);

    const auto raw = raw_options_json(db_path, id);
    EXPECT_EQ(raw.find(password), std::string::npos) << raw;
    EXPECT_EQ(raw.find(token), std::string::npos) << raw;
    EXPECT_NE(raw.find("keep-visible"), std::string::npos) << raw;
    const auto parsed = json::parse(raw);
    ASSERT_TRUE(parsed.contains(TaskCredentialStore::kProxyPasswordRefField));
    ASSERT_TRUE(parsed.contains("header_refs"));
    EXPECT_TRUE(TaskCredentialStore::is_ref(
        parsed[TaskCredentialStore::kProxyPasswordRefField].get<std::string>()));
    EXPECT_TRUE(TaskCredentialStore::is_ref(
        parsed["header_refs"]["Authorization"].get<std::string>()));
    EXPECT_FALSE(parsed.contains("proxy_password"));
    EXPECT_EQ(parsed["headers"]["X-Trace-Id"], "keep-visible");
    EXPECT_EQ(parsed["headers"].count("Authorization"), 0u);

    const auto loaded = storage.get_task(id);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->options.proxy_password, password);
    EXPECT_EQ(loaded->options.headers.at("Authorization"), token);
    EXPECT_EQ(loaded->options.headers.at("X-Trace-Id"), "keep-visible");
    EXPECT_TRUE(fs::exists(config.db_path + ".credentials.db"));
#ifndef _WIN32
    struct stat st{};
    ASSERT_EQ(::stat((config.db_path + ".credentials.db").c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600);
#endif
}

TEST(TaskCredentialStoreTest, LegacyPlaintextOptionsMigrateToReferencesIdempotently) {
    TempDir dir;
    const auto db_path = dir.path / "legacy.db";
    {
        TaskStorageConfig config;
        config.db_path = db_path.string();
        TaskStorage init(config);
        ASSERT_TRUE(init.initialize());
    }
    const std::string password = "FICTIONAL-OLD-PASSWORD-4e1d";
    const std::string token = "Bearer FICTIONAL-OLD-TOKEN-8a5c";
    const json legacy = {
        {"proxy_username", "old-user"}, {"proxy_password", password},
        {"headers", {{"Authorization", token}, {"Accept", "*/*"}}}
    };
    insert_legacy_row(db_path, legacy.dump());

    TaskStorageConfig config;
    config.db_path = db_path.string();
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());

    const auto raw = raw_options_json(db_path, 4242);
    EXPECT_EQ(raw.find(password), std::string::npos) << raw;
    EXPECT_EQ(raw.find(token), std::string::npos) << raw;
    const auto parsed = json::parse(raw);
    EXPECT_TRUE(parsed.contains(TaskCredentialStore::kProxyPasswordRefField));
    EXPECT_TRUE(parsed.contains("header_refs"));
    EXPECT_EQ(parsed["headers"]["Accept"], "*/*");

    const auto loaded = storage.get_task(4242);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_EQ(loaded->options.proxy_password, password);
    EXPECT_EQ(loaded->options.headers.at("Authorization"), token);
    EXPECT_EQ(loaded->options.headers.at("Accept"), "*/*");

    const auto refs = raw;
    const auto secret_count = storage.credential_store()->size();
    TaskStorage reopened(config);
    ASSERT_TRUE(reopened.initialize());
    EXPECT_EQ(raw_options_json(db_path, 4242), refs);
    EXPECT_EQ(reopened.credential_store()->size(), secret_count);
}

TEST(TaskCredentialStoreTest, MissingCredentialReferenceSurfacesRecoverableError) {
    TempDir dir;
    TaskStorageConfig config;
    config.db_path = (dir.path / "tasks.db").string();
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());

    const auto id = storage.create_task(
        make_record("FICTIONAL-REVOKED-PASSWORD", "Bearer FICTIONAL-REVOKED-TOKEN"));
    ASSERT_NE(id, falcon::INVALID_TASK_ID);
    const auto parsed = json::parse(raw_options_json(fs::path(config.db_path), id));
    const auto proxy_ref = parsed[TaskCredentialStore::kProxyPasswordRefField].get<std::string>();
    const auto auth_ref = parsed["header_refs"]["Authorization"].get<std::string>();

    ASSERT_TRUE(storage.credential_store()->erase(auth_ref));
    try {
        storage.get_task(id);
        FAIL() << "Expected MissingTaskCredential for header";
    } catch (const MissingTaskCredential& error) {
        EXPECT_EQ(error.ref(), auth_ref);
        EXPECT_EQ(error.field(), "header:Authorization");
    }

    ASSERT_TRUE(storage.credential_store()->erase(proxy_ref));
    try {
        storage.get_task(id);
        FAIL() << "Expected MissingTaskCredential";
    } catch (const MissingTaskCredential& error) {
        EXPECT_EQ(error.ref(), proxy_ref);
        EXPECT_EQ(error.field(), "proxy_password");
    }
    EXPECT_THROW(storage.list_tasks(), MissingTaskCredential);
}

TEST(TaskCredentialStoreTest, PlainOptionsWithoutSecretsKeepExistingShape) {
    TempDir dir;
    TaskStorageConfig config;
    config.db_path = (dir.path / "plain.db").string();
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());

    TaskRecord record;
    record.url = "test://plain";
    record.options.headers["X-Trace-Id"] = "visible";
    const auto id = storage.create_task(record);
    ASSERT_NE(id, falcon::INVALID_TASK_ID);
    const auto parsed = json::parse(raw_options_json(fs::path(config.db_path), id));
    EXPECT_FALSE(parsed.contains(TaskCredentialStore::kProxyPasswordRefField));
    EXPECT_FALSE(parsed.contains(TaskCredentialStore::kHeaderRefsField));
    EXPECT_EQ(parsed["headers"]["X-Trace-Id"], "visible");
    EXPECT_EQ(storage.credential_store()->size(), 0u);
}
