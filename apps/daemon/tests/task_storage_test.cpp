/**
 * @file task_storage_test.cpp
 * @brief Unit tests for TaskStorage
 * @author Falcon Team
 * @date 2025-12-28
 */

#include <gtest/gtest.h>

#ifdef FALCON_HAS_SQLITE3

#include "storage/task_storage.hpp"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <cstdio>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <sqlite3.h>

namespace {

using falcon::INVALID_TASK_ID;
using falcon::TaskId;
using falcon::TaskStatus;
using falcon::daemon::TaskQueryOptions;
using falcon::daemon::TaskRecord;
using falcon::daemon::TaskStorage;
using falcon::daemon::TaskStorageConfig;

class TaskStorageTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Use in-memory database for tests
        TaskStorageConfig config;
        config.db_path = ":memory:";
        config.enable_wal_mode = false;  // WAL not supported for in-memory

        storage_ = std::make_unique<TaskStorage>(config);
        ASSERT_TRUE(storage_->initialize());
    }

    void TearDown() override {
        storage_.reset();
    }

    TaskRecord create_test_record(const std::string& url = "https://example.com/file.zip") {
        TaskRecord record;
        record.url = url;
        record.output_path = "/tmp/file.zip";
        record.status = TaskStatus::Pending;
        record.progress = 0.0;
        record.total_bytes = 1024 * 1024;
        record.downloaded_bytes = 0;
        record.speed = 0;
        record.created_at = std::chrono::system_clock::now();
        record.updated_at = std::chrono::system_clock::now();

        record.options.max_connections = 4;
        record.options.timeout_seconds = 30;
        record.options.user_agent = "Falcon/0.1.0";

        return record;
    }

    std::unique_ptr<TaskStorage> storage_;
};

// ============================================================================
// Initialization Tests
// ============================================================================

TEST_F(TaskStorageTest, InitializeSuccess) {
    EXPECT_TRUE(storage_->is_ready());
}

TEST_F(TaskStorageTest, GetDbPath) {
    EXPECT_EQ(":memory:", storage_->get_db_path());
}

// ============================================================================
// CRUD Tests
// ============================================================================

TEST_F(TaskStorageTest, CreateTask) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_NE(INVALID_TASK_ID, id);
    EXPECT_GT(id, 0);
}

TEST_F(TaskStorageTest, GetTask) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());

    EXPECT_EQ(id, retrieved->id);
    EXPECT_EQ(record.url, retrieved->url);
    EXPECT_EQ(record.output_path, retrieved->output_path);
    EXPECT_EQ(record.status, retrieved->status);
}

TEST_F(TaskStorageTest, GetTaskNotFound) {
    auto result = storage_->get_task(99999);
    EXPECT_FALSE(result.has_value());
}

TEST_F(TaskStorageTest, UpdateTask) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    // Update the record
    record.url = "https://example.com/updated.zip";
    record.status = TaskStatus::Downloading;
    record.progress = 0.5;
    record.downloaded_bytes = 512 * 1024;
    record.updated_at = std::chrono::system_clock::now();

    EXPECT_TRUE(storage_->update_task(id, record));

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());

    EXPECT_EQ("https://example.com/updated.zip", retrieved->url);
    EXPECT_EQ(TaskStatus::Downloading, retrieved->status);
    EXPECT_DOUBLE_EQ(0.5, retrieved->progress);
}

TEST_F(TaskStorageTest, DeleteTask) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_TRUE(storage_->task_exists(id));
    EXPECT_TRUE(storage_->delete_task(id));
    EXPECT_FALSE(storage_->task_exists(id));
}

TEST_F(TaskStorageTest, DeleteNonExistentTask) {
    EXPECT_FALSE(storage_->delete_task(99999));
}

TEST_F(TaskStorageTest, TaskExists) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_TRUE(storage_->task_exists(id));
    EXPECT_FALSE(storage_->task_exists(99999));
}

// ============================================================================
// Query Tests
// ============================================================================

TEST_F(TaskStorageTest, ListTasks) {
    // Create multiple tasks
    for (int i = 0; i < 5; ++i) {
        auto record = create_test_record("https://example.com/file" + std::to_string(i) + ".zip");
        storage_->create_task(record);
    }

    auto tasks = storage_->list_tasks();
    EXPECT_EQ(5, tasks.size());
}

TEST_F(TaskStorageTest, ListTasksWithLimit) {
    for (int i = 0; i < 10; ++i) {
        auto record = create_test_record("https://example.com/file" + std::to_string(i) + ".zip");
        storage_->create_task(record);
    }

    TaskQueryOptions options;
    options.limit = 3;

    auto tasks = storage_->list_tasks(options);
    EXPECT_EQ(3, tasks.size());
}

TEST_F(TaskStorageTest, ListTasksWithStatusFilter) {
    // Create tasks with different statuses
    auto record1 = create_test_record("https://example.com/pending.zip");
    TaskId id1 = storage_->create_task(record1);

    auto record2 = create_test_record("https://example.com/downloading.zip");
    TaskId id2 = storage_->create_task(record2);
    storage_->update_status(id2, TaskStatus::Downloading);

    auto record3 = create_test_record("https://example.com/completed.zip");
    TaskId id3 = storage_->create_task(record3);
    storage_->update_status(id3, TaskStatus::Completed);

    TaskQueryOptions options;
    options.status_filter = TaskStatus::Downloading;

    auto tasks = storage_->list_tasks(options);
    ASSERT_EQ(1, tasks.size());
    EXPECT_EQ(id2, tasks[0].id);
}

TEST_F(TaskStorageTest, GetTasksByStatus) {
    auto record1 = create_test_record("https://example.com/file1.zip");
    TaskId id1 = storage_->create_task(record1);
    storage_->update_status(id1, TaskStatus::Completed);

    auto record2 = create_test_record("https://example.com/file2.zip");
    TaskId id2 = storage_->create_task(record2);
    storage_->update_status(id2, TaskStatus::Completed);

    auto record3 = create_test_record("https://example.com/file3.zip");
    storage_->create_task(record3);  // Pending

    auto completed = storage_->get_tasks_by_status(TaskStatus::Completed);
    EXPECT_EQ(2, completed.size());

    auto pending = storage_->get_tasks_by_status(TaskStatus::Pending);
    EXPECT_EQ(1, pending.size());
}

TEST_F(TaskStorageTest, GetActiveTasks) {
    auto record1 = create_test_record("https://example.com/file1.zip");
    TaskId id1 = storage_->create_task(record1);
    storage_->update_status(id1, TaskStatus::Downloading);

    auto record2 = create_test_record("https://example.com/file2.zip");
    TaskId id2 = storage_->create_task(record2);
    storage_->update_status(id2, TaskStatus::Preparing);

    auto record3 = create_test_record("https://example.com/file3.zip");
    storage_->create_task(record3);  // Pending

    auto active = storage_->get_active_tasks();
    EXPECT_EQ(2, active.size());
}

TEST_F(TaskStorageTest, CountTasks) {
    for (int i = 0; i < 5; ++i) {
        auto record = create_test_record("https://example.com/file" + std::to_string(i) + ".zip");
        TaskId id = storage_->create_task(record);
        if (i < 2) {
            storage_->update_status(id, TaskStatus::Completed);
        }
    }

    EXPECT_EQ(5, storage_->count_all_tasks());
    EXPECT_EQ(2, storage_->count_tasks_by_status(TaskStatus::Completed));
    EXPECT_EQ(3, storage_->count_tasks_by_status(TaskStatus::Pending));
}

// ============================================================================
// Update Operations Tests
// ============================================================================

TEST_F(TaskStorageTest, UpdateProgress) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_TRUE(storage_->update_progress(id, 512 * 1024, 0.5, 1024 * 1024));

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());

    EXPECT_EQ(512 * 1024, retrieved->downloaded_bytes);
    EXPECT_DOUBLE_EQ(0.5, retrieved->progress);
    EXPECT_EQ(1024 * 1024, retrieved->speed);
}

TEST_F(TaskStorageTest, UpdateProgressPersistsTotalBytesMonotonic) {
    auto record = create_test_record();
    record.total_bytes = 0;  // 建档时总长未知（addUri 真实形态）
    TaskId id = storage_->create_task(record);

    // 总长随进度事件首次已知时落库
    EXPECT_TRUE(storage_->update_progress(id, 100, 0.1, 1024, 1000));
    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());
    EXPECT_EQ(1000, retrieved->total_bytes);

    // 未知总长（0）不覆盖已知值
    EXPECT_TRUE(storage_->update_progress(id, 200, 0.2, 1024, 0));
    retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());
    EXPECT_EQ(1000, retrieved->total_bytes);
    EXPECT_EQ(200, retrieved->downloaded_bytes);

    // 只升不降：更小的 total 不缩水
    EXPECT_TRUE(storage_->update_progress(id, 300, 0.3, 1024, 500));
    retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());
    EXPECT_EQ(1000, retrieved->total_bytes);
}

TEST_F(TaskStorageTest, UpdateStatus) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_TRUE(storage_->update_status(id, TaskStatus::Paused));

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());
    EXPECT_EQ(TaskStatus::Paused, retrieved->status);
}

TEST_F(TaskStorageTest, MarkCompleted) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_TRUE(storage_->mark_completed(id));

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());

    EXPECT_EQ(TaskStatus::Completed, retrieved->status);
    EXPECT_DOUBLE_EQ(1.0, retrieved->progress);
    EXPECT_TRUE(retrieved->completed_at.has_value());
}

TEST_F(TaskStorageTest, MarkFailed) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);

    EXPECT_TRUE(storage_->mark_failed(id, "Connection timeout"));

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());

    EXPECT_EQ(TaskStatus::Failed, retrieved->status);
    EXPECT_EQ("Connection timeout", retrieved->error_message);
}

TEST_F(TaskStorageTest, GetMaxTaskId) {
    // 空表返回 nullopt
    EXPECT_FALSE(storage_->get_max_task_id().has_value());

    TaskId first = storage_->create_task(create_test_record());
    TaskId second = storage_->create_task(create_test_record());

    auto max_id = storage_->get_max_task_id();
    ASSERT_TRUE(max_id.has_value());
    EXPECT_EQ(*max_id, std::max(first, second));

    // 删除最大 id 记录后应回落到剩余记录的最大值
    storage_->delete_task(std::max(first, second));
    max_id = storage_->get_max_task_id();
    ASSERT_TRUE(max_id.has_value());
    EXPECT_EQ(*max_id, std::min(first, second));
}

// ============================================================================
// Options Serialization Tests
// ============================================================================

TEST_F(TaskStorageTest, OptionsSerialization) {
    auto record = create_test_record();
    record.options.max_connections = 8;
    record.options.timeout_seconds = 60;
    record.options.user_agent = "CustomAgent/1.0";
    record.options.proxy = "http://proxy:8080";
    record.options.headers["Authorization"] = "Bearer token123";
    record.options.headers["X-Custom"] = "value";
    record.options.overwrite_existing = true;
    record.options.auto_file_renaming = true;
    record.options.conditional_get = true;
    record.options.file_allocation = "prealloc";
    record.options.pull_multi_source = true;
    record.options.expected_sha256 = std::string(64, 'a');

    TaskId id = storage_->create_task(record);

    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());

    EXPECT_EQ(8, retrieved->options.max_connections);
    EXPECT_EQ(60, retrieved->options.timeout_seconds);
    EXPECT_EQ("CustomAgent/1.0", retrieved->options.user_agent);
    EXPECT_EQ("http://proxy:8080", retrieved->options.proxy);
    EXPECT_EQ(2, retrieved->options.headers.size());
    EXPECT_EQ("Bearer token123", retrieved->options.headers["Authorization"]);
    EXPECT_EQ("value", retrieved->options.headers["X-Custom"]);
    EXPECT_TRUE(retrieved->options.overwrite_existing);
    EXPECT_TRUE(retrieved->options.auto_file_renaming);
    EXPECT_TRUE(retrieved->options.conditional_get);
    EXPECT_EQ("prealloc", retrieved->options.file_allocation);
    EXPECT_TRUE(retrieved->options.pull_multi_source);
    EXPECT_EQ(std::string(64, 'a'), retrieved->options.expected_sha256);
}

TEST_F(TaskStorageTest, MultiSourceOptionsSurviveStorageReopen) {
    const auto db_path = std::filesystem::temp_directory_path() /
        ("falcon-multisource-reopen-" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) +
         ".db");
    TaskStorageConfig config;
    config.db_path = db_path.string();
    config.enable_wal_mode = false;

    TaskId id = INVALID_TASK_ID;
    {
        TaskStorage first(config);
        ASSERT_TRUE(first.initialize());
        auto record = create_test_record();
        record.options.pull_multi_source = true;
        record.options.expected_sha256 = std::string(64, 'b');
        id = first.create_task(record);
        ASSERT_NE(id, INVALID_TASK_ID);
    }
    {
        TaskStorage reopened(config);
        ASSERT_TRUE(reopened.initialize());
        const auto restored = reopened.get_task(id);
        ASSERT_TRUE(restored.has_value());
        EXPECT_TRUE(restored->options.pull_multi_source);
        EXPECT_EQ(std::string(64, 'b'), restored->options.expected_sha256);
    }
    std::error_code ignored;
    std::filesystem::remove(db_path, ignored);
}

TEST_F(TaskStorageTest, P2spShareOptionRoundTripAndLegacyRows) {
    // 显式覆写值往返
    auto record = create_test_record();
    record.options.p2sp_share = "false";
    TaskId id = storage_->create_task(record);
    auto retrieved = storage_->get_task(id);
    ASSERT_TRUE(retrieved.has_value());
    EXPECT_EQ("false", retrieved->options.p2sp_share);

    // 缺省空串不落列：读取回落默认空串（旧档零变化）
    auto record2 = create_test_record();
    record2.url = "test://local/p2sp-legacy.bin";
    TaskId id2 = storage_->create_task(record2);
    auto retrieved2 = storage_->get_task(id2);
    ASSERT_TRUE(retrieved2.has_value());
    EXPECT_EQ("", retrieved2->options.p2sp_share);
}

// ============================================================================
// Maintenance Tests
// ============================================================================

TEST_F(TaskStorageTest, DeleteAllTasks) {
    for (int i = 0; i < 5; ++i) {
        auto record = create_test_record("https://example.com/file" + std::to_string(i) + ".zip");
        storage_->create_task(record);
    }

    EXPECT_EQ(5, storage_->count_all_tasks());
    EXPECT_TRUE(storage_->delete_all_tasks());
    EXPECT_EQ(0, storage_->count_all_tasks());
}

TEST_F(TaskStorageTest, Vacuum) {
    // Create and delete some tasks to fragment the database
    for (int i = 0; i < 10; ++i) {
        auto record = create_test_record("https://example.com/file" + std::to_string(i) + ".zip");
        TaskId id = storage_->create_task(record);
        if (i % 2 == 0) {
            storage_->delete_task(id);
        }
    }

    EXPECT_TRUE(storage_->vacuum());
}

// ============================================================================
// Initialization failure / error surface / cleanup / move（覆盖率批次 L）
// ============================================================================

// 打不开的库路径（父目录不存在）：initialize 失败并留下 last_error
TEST_F(TaskStorageTest, InitializeOpenFailure) {
    TaskStorageConfig config;
    config.db_path = (std::filesystem::temp_directory_path() /
                      "falcon_no_such_dir/sub/tasks.db").string();

    TaskStorage bad(config);
    EXPECT_FALSE(bad.initialize());
    EXPECT_FALSE(bad.is_ready());
    EXPECT_FALSE(bad.get_last_error().empty());
}

// 库文件不是 SQLite 数据库：建表阶段失败，initialize 关闭连接返回 false
TEST_F(TaskStorageTest, InitializeNonDatabaseFile) {
    auto path = (std::filesystem::temp_directory_path() /
                 ("falcon_not_a_db_" +
                  std::to_string(std::chrono::steady_clock::now()
                                     .time_since_epoch().count()) + ".db")).string();
    {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << std::string(256, (char)0xAB);
    }

    TaskStorageConfig config;
    config.db_path = path;
    config.enable_wal_mode = false;
    TaskStorage bad(config);
    EXPECT_FALSE(bad.initialize());
    EXPECT_FALSE(bad.is_ready());
    EXPECT_FALSE(bad.get_last_error().empty());
    std::filesystem::remove(path);
}

// completed_at 有值：create 写入毫秒时间戳，get 回读还原
TEST_F(TaskStorageTest, CreateTaskWithCompletedAt) {
    auto record = create_test_record();
    record.status = TaskStatus::Completed;
    auto completed = std::chrono::system_clock::now();
    record.completed_at = completed;

    TaskId id = storage_->create_task(record);
    ASSERT_NE(INVALID_TASK_ID, id);

    auto loaded = storage_->get_task(id);
    ASSERT_TRUE(loaded.has_value());
    ASSERT_TRUE(loaded->completed_at.has_value());
    EXPECT_LT(std::chrono::abs(*loaded->completed_at - completed),
              std::chrono::seconds(2));
}

// 显式 id 路径（daemon addUri 把引擎任务 id 写入 record.id）：曾因末尾三个
// 时间戳用固定下标绑定（10/11/12），比自增变体多占一位导致 options_json
// 被覆盖、completed_at 漏绑成 NULL。回归：显式 id 下全部字段按位还原。
TEST_F(TaskStorageTest, CreateTaskWithExplicitIdPreservesAllBoundFields) {
    auto record = create_test_record();
    record.id = 4300;
    record.status = TaskStatus::Completed;
    auto created = std::chrono::system_clock::now() - std::chrono::hours(2);
    auto updated = std::chrono::system_clock::now() - std::chrono::hours(1);
    auto completed = std::chrono::system_clock::now() - std::chrono::minutes(30);
    record.created_at = created;
    record.updated_at = updated;
    record.completed_at = completed;

    ASSERT_EQ(storage_->create_task(record), TaskId{4300});

    auto loaded = storage_->get_task(4300);
    ASSERT_TRUE(loaded.has_value());
    EXPECT_LT(std::chrono::abs(*loaded->completed_at - completed),
              std::chrono::seconds(2));
    EXPECT_LT(std::chrono::abs(loaded->created_at - created),
              std::chrono::seconds(2));
    EXPECT_LT(std::chrono::abs(loaded->updated_at - updated),
              std::chrono::seconds(2));
    // options_json 未被时间戳覆盖（同一位曾经被 created_ts 抢占）
    EXPECT_EQ(loaded->options.max_connections, 4);
    EXPECT_EQ(loaded->options.timeout_seconds, 30u);
    EXPECT_EQ(loaded->options.user_agent, "Falcon/0.1.0");
}

// 显式 id 重复插入：UNIQUE 约束使 step 失败，返回 INVALID_TASK_ID
TEST_F(TaskStorageTest, CreateTaskDuplicateExplicitIdFails) {
    auto record = create_test_record();
    record.id = 4200;
    TaskId first = storage_->create_task(record);
    ASSERT_NE(INVALID_TASK_ID, first);

    EXPECT_EQ(INVALID_TASK_ID, storage_->create_task(record));
    EXPECT_FALSE(storage_->get_last_error().empty());
}

// update 通道同样承载 completed_at
TEST_F(TaskStorageTest, UpdateTaskWithCompletedAt) {
    auto record = create_test_record();
    TaskId id = storage_->create_task(record);
    ASSERT_NE(INVALID_TASK_ID, id);

    auto completed = std::chrono::system_clock::now();
    record.completed_at = completed;
    record.status = TaskStatus::Completed;
    ASSERT_TRUE(storage_->update_task(id, record));

    auto loaded = storage_->get_task(id);
    ASSERT_TRUE(loaded.has_value());
    ASSERT_TRUE(loaded->completed_at.has_value());
    EXPECT_LT(std::chrono::abs(*loaded->completed_at - completed),
              std::chrono::seconds(2));
}

// limit + offset 分页（created_at 显式错开保证 ORDER BY 次序确定）
TEST_F(TaskStorageTest, ListTasksWithOffset) {
    auto base = std::chrono::system_clock::now();
    for (int i = 0; i < 3; ++i) {
        auto record = create_test_record("https://example.com/paged" +
                                         std::to_string(i) + ".zip");
        record.created_at = base + std::chrono::minutes(i);
        storage_->create_task(record);
    }

    TaskQueryOptions options;
    options.limit = 2;
    options.offset = 1;
    auto page = storage_->list_tasks(options);
    ASSERT_EQ(2u, page.size());
    // 默认按 created_at 降序：paged2 > paged1 > paged0，跳过第 1 条
    EXPECT_EQ("https://example.com/paged1.zip", page[0].url);
    EXPECT_EQ("https://example.com/paged0.zip", page[1].url);
}

// 过期清理：只删「Completed 且 completed_at 早于保留期」的行；
// 未初始化实例返回 0
TEST_F(TaskStorageTest, CleanupCompletedTasks) {
    namespace chrono = std::chrono;
    auto old_completed = create_test_record("https://example.com/old1.zip");
    old_completed.status = TaskStatus::Completed;
    old_completed.completed_at = chrono::system_clock::now() - chrono::hours(24 * 30);
    storage_->create_task(old_completed);

    auto old_completed2 = create_test_record("https://example.com/old2.zip");
    old_completed2.status = TaskStatus::Completed;
    old_completed2.completed_at = chrono::system_clock::now() - chrono::hours(24 * 30);
    TaskId keep_pending_check = storage_->create_task(old_completed2);

    auto fresh_completed = create_test_record("https://example.com/fresh.zip");
    fresh_completed.status = TaskStatus::Completed;
    fresh_completed.completed_at = chrono::system_clock::now();
    storage_->create_task(fresh_completed);

    auto old_pending = create_test_record("https://example.com/pending.zip");
    old_pending.status = TaskStatus::Pending;
    storage_->create_task(old_pending);

    EXPECT_EQ(2, storage_->cleanup_completed_tasks(7));
    EXPECT_FALSE(storage_->task_exists(keep_pending_check));
    EXPECT_EQ(2, storage_->count_all_tasks());  // fresh + pending 留存
    EXPECT_EQ(1, storage_->count_tasks_by_status(TaskStatus::Completed));
    EXPECT_EQ(1, storage_->count_tasks_by_status(TaskStatus::Pending));

    // 再次清理无可删行
    EXPECT_EQ(0, storage_->cleanup_completed_tasks(7));

    // 未初始化实例：返回 0
    TaskStorageConfig config;
    TaskStorage cold(config);
    EXPECT_EQ(0, cold.cleanup_completed_tasks(7));
}

// move 语义：move 构造与 move 赋值后目标实例接管连接可正常工作
TEST_F(TaskStorageTest, MoveSemantics) {
    TaskId id = storage_->create_task(create_test_record());
    ASSERT_NE(INVALID_TASK_ID, id);

    TaskStorage moved_to(std::move(*storage_));
    EXPECT_TRUE(moved_to.is_ready());
    EXPECT_TRUE(moved_to.task_exists(id));

    TaskStorage assigned_to(TaskStorageConfig{});
    assigned_to = std::move(moved_to);
    EXPECT_TRUE(assigned_to.is_ready());
    EXPECT_TRUE(assigned_to.task_exists(id));
}

} // anonymous namespace

// ============================================================================
// 文件库专属：外部直连篡改/加锁触发的 sqlite 失败路径（内存库无法第二连接）
// ============================================================================

namespace {

/// 临时文件库目录（进程内唯一名，测完清理）
unsigned long long current_process_id() {
#ifdef _WIN32
    return static_cast<unsigned long long>(::_getpid());
#else
    return static_cast<unsigned long long>(::getpid());
#endif
}

class ScopedDbDir {
public:
    ScopedDbDir() {
        path_ = std::filesystem::temp_directory_path() /
                ("falcon_ts_busy_" + std::to_string(current_process_id()) + "_" +
                 std::to_string(counter_++));
        std::filesystem::create_directories(path_);
    }
    ~ScopedDbDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    std::filesystem::path db_path() const { return path_ / "tasks.db"; }

private:
    static inline unsigned long long counter_ = 0;
    std::filesystem::path path_;
};

TaskRecord file_test_record() {
    TaskRecord record;
    record.url = "https://example.com/file.zip";
    record.output_path = "/tmp/file.zip";
    record.status = TaskStatus::Pending;
    record.total_bytes = 4096;
    return record;
}

} // namespace

// 第二连接持 BEGIN EXCLUSIVE 事务：TaskStorage 的每个 CRUD/统计方法在
// prepare/step 上撞 SQLITE_BUSY，必须走各自的失败返回并记录 last_error
TEST(TaskStorageFileTest, MethodsFailWhileDbLockedExclusively) {
    ScopedDbDir dir;
    TaskStorageConfig config;
    config.db_path = dir.db_path().string();
    config.enable_wal_mode = false;
    config.busy_timeout_ms = 10;  // 锁期间各方法快速失败，不拖慢测试
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());
    const TaskId id = storage.create_task(file_test_record());
    ASSERT_NE(INVALID_TASK_ID, id);

    sqlite3* locker = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(dir.db_path().string().c_str(), &locker));
    char* errmsg = nullptr;
    ASSERT_EQ(SQLITE_OK,
              sqlite3_exec(locker, "BEGIN EXCLUSIVE;", nullptr, nullptr, &errmsg))
        << (errmsg ? errmsg : "");
    sqlite3_free(errmsg);

    const TaskRecord record = file_test_record();
    EXPECT_EQ(INVALID_TASK_ID, storage.create_task(record));
    EXPECT_FALSE(storage.get_task(id).has_value());
    EXPECT_FALSE(storage.update_task(id, record));
    EXPECT_FALSE(storage.delete_task(id));
    EXPECT_FALSE(storage.task_exists(id));
    EXPECT_TRUE(storage.list_tasks().empty());
    EXPECT_TRUE(storage.get_tasks_by_status(TaskStatus::Pending).empty());
    EXPECT_TRUE(storage.get_active_tasks().empty());
    EXPECT_EQ(0, storage.count_tasks_by_status(TaskStatus::Pending));
    EXPECT_EQ(0, storage.count_all_tasks());
    EXPECT_FALSE(storage.get_max_task_id().has_value());
    EXPECT_FALSE(storage.update_progress(id, 1, 0.5, 1));
    EXPECT_FALSE(storage.update_status(id, TaskStatus::Paused));
    EXPECT_FALSE(storage.mark_completed(id));
    EXPECT_FALSE(storage.mark_failed(id, "boom"));
    EXPECT_FALSE(storage.delete_all_tasks());
    EXPECT_FALSE(storage.vacuum());
    EXPECT_EQ(0, storage.cleanup_completed_tasks(7));
    EXPECT_FALSE(storage.get_last_error().empty());

    sqlite3_close(locker);  // 释放锁后库必须完好可用
    EXPECT_TRUE(storage.task_exists(id));
    EXPECT_EQ(1, storage.count_all_tasks());
}

// 库内 options_json 非法（外部篡改/旧版本残留）：list 读回必须吞掉解析
// 异常，该行以默认 options 返回而不是向上传播
TEST(TaskStorageFileTest, ListTasksToleratesMalformedOptionsJson) {
    ScopedDbDir dir;
    TaskStorageConfig config;
    config.db_path = dir.db_path().string();
    config.enable_wal_mode = false;
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());
    const TaskId id = storage.create_task(file_test_record());
    ASSERT_NE(INVALID_TASK_ID, id);

    sqlite3* raw = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(dir.db_path().string().c_str(), &raw));
    char* errmsg = nullptr;
    ASSERT_EQ(SQLITE_OK,
              sqlite3_exec(raw, "UPDATE tasks SET options_json = '{bad json';",
                           nullptr, nullptr, &errmsg))
        << (errmsg ? errmsg : "");
    sqlite3_free(errmsg);
    sqlite3_close(raw);

    const auto tasks = storage.list_tasks();
    ASSERT_EQ(1u, tasks.size());
    EXPECT_EQ(id, tasks[0].id);
    // 解析失败吞掉异常，options 落回默认构造值（而非崩溃/丢行）
    EXPECT_EQ(falcon::DownloadOptions{}.max_connections,
              tasks[0].options.max_connections);
}

// 第二连接 DROP TABLE 后 schema cookie 变化：TaskStorage 连接下次 prepare
// 强制重读 schema 得 "no such table" —— 覆盖各方法 prepare 失败分支
TEST(TaskStorageFileTest, AllMethodsFailWhenTableDropped) {
    ScopedDbDir dir;
    TaskStorageConfig config;
    config.db_path = dir.db_path().string();
    config.enable_wal_mode = false;
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());
    const TaskId id = storage.create_task(file_test_record());
    ASSERT_NE(INVALID_TASK_ID, id);

    sqlite3* raw = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(dir.db_path().string().c_str(), &raw));
    char* errmsg = nullptr;
    ASSERT_EQ(SQLITE_OK,
              sqlite3_exec(raw, "DROP TABLE tasks;", nullptr, nullptr, &errmsg))
        << (errmsg ? errmsg : "");
    sqlite3_free(errmsg);
    sqlite3_close(raw);

    const TaskRecord record = file_test_record();
    // 首条语句的 prepare_v2 会吞掉一次 SQLITE_SCHEMA 自动重编并走 step
    // 失败收口，因此先用一条查询让 schema cache 失效落到文件真身，
    // 其后 create/get 才能命中各自的 prepare 失败分支
    EXPECT_FALSE(storage.task_exists(id));
    EXPECT_FALSE(storage.get_task(id).has_value());
    EXPECT_EQ(INVALID_TASK_ID, storage.create_task(record));
    EXPECT_FALSE(storage.update_task(id, record));
    EXPECT_FALSE(storage.delete_task(id));
    EXPECT_FALSE(storage.task_exists(id));
    EXPECT_TRUE(storage.list_tasks().empty());
    EXPECT_TRUE(storage.get_tasks_by_status(TaskStatus::Pending).empty());
    EXPECT_TRUE(storage.get_active_tasks().empty());
    EXPECT_EQ(0, storage.count_tasks_by_status(TaskStatus::Pending));
    EXPECT_EQ(0, storage.count_all_tasks());
    EXPECT_FALSE(storage.get_max_task_id().has_value());
    EXPECT_FALSE(storage.update_progress(id, 1, 0.5, 1));
    EXPECT_FALSE(storage.update_status(id, TaskStatus::Paused));
    EXPECT_FALSE(storage.mark_completed(id));
    EXPECT_FALSE(storage.mark_failed(id, "boom"));
    EXPECT_EQ(0, storage.cleanup_completed_tasks(7));
    // vacuum 不引用 tasks 表，schema 损坏下仍可成功——不在此例断言
    EXPECT_NE(std::string::npos, storage.get_last_error().find("no such table"));
}

// ============================================================================
// P2SP-S3-2 分片位图持久化（docs/design/p2sp-segmented-pull.md §4）
// ============================================================================

// 基础 CRUD 往返：多分片落库 → 有序读回 → 同 offset upsert 替换 → 按任务键清空
TEST_F(TaskStorageTest, PullSegmentsUpsertLoadReplaceAndClear) {
    const std::string key = "7";  // 任务键 = 数值 TaskId 的字符串形态
    // 表随 initialize 自动建好，初始为空
    EXPECT_TRUE(storage_->load_pull_segments(key).empty());

    EXPECT_TRUE(storage_->upsert_pull_segment(key, 16 * 1024 * 1024,
                                              8 * 1024 * 1024, "http://a/f"));
    EXPECT_TRUE(storage_->upsert_pull_segment(key, 0, 8 * 1024 * 1024, "http://b/f"));
    EXPECT_TRUE(storage_->upsert_pull_segment(key, 8 * 1024 * 1024,
                                              8 * 1024 * 1024, "http://c/f"));

    // 乱序 upsert，读回必须按 offset 升序（恢复时逐分片校验拼接线）
    auto rows = storage_->load_pull_segments(key);
    ASSERT_EQ(3u, rows.size());
    EXPECT_EQ(std::uint64_t{0}, rows[0].offset);
    EXPECT_EQ(std::uint64_t{8 * 1024 * 1024}, rows[1].offset);
    EXPECT_EQ(std::uint64_t{16 * 1024 * 1024}, rows[2].offset);
    EXPECT_EQ(std::uint64_t{8 * 1024 * 1024}, rows[0].length);
    EXPECT_EQ("http://b/f", rows[0].source);
    EXPECT_EQ("http://a/f", rows[2].source);

    // 同 (task_id, offset) 是 upsert 键：只替换 length/source，行数不变
    EXPECT_TRUE(storage_->upsert_pull_segment(key, 8 * 1024 * 1024,
                                              1024, "http://d/f"));
    rows = storage_->load_pull_segments(key);
    ASSERT_EQ(3u, rows.size());
    EXPECT_EQ(std::uint64_t{1024}, rows[1].length);
    EXPECT_EQ("http://d/f", rows[1].source);

    EXPECT_TRUE(storage_->clear_pull_segments(key));
    EXPECT_TRUE(storage_->load_pull_segments(key).empty());
    EXPECT_TRUE(storage_->clear_pull_segments(key));  // 清空已空的键仍成功
}

// 任务键相互独立：一个任务的位图不影响其他任务
TEST_F(TaskStorageTest, PullSegmentsArePerTaskKey) {
    EXPECT_TRUE(storage_->upsert_pull_segment("1", 0, 8388608, "s1"));
    EXPECT_TRUE(storage_->upsert_pull_segment("2", 0, 4096, "s2"));
    EXPECT_TRUE(storage_->upsert_pull_segment("2", 8388608, 100, "s2b"));

    auto rows = storage_->load_pull_segments("1");
    ASSERT_EQ(1u, rows.size());
    EXPECT_EQ("s1", rows[0].source);

    rows = storage_->load_pull_segments("2");
    ASSERT_EQ(2u, rows.size());
    EXPECT_EQ(std::uint64_t{0}, rows[0].offset);
    EXPECT_EQ(std::uint64_t{8388608}, rows[1].offset);

    EXPECT_TRUE(storage_->clear_pull_segments("1"));
    EXPECT_TRUE(storage_->load_pull_segments("1").empty());
    EXPECT_EQ(2u, storage_->load_pull_segments("2").size());  // 键 2 不受影响
}

// 文件库：停机后重开进程仍读回同一位图（断点恢复 round-trip 的存储侧）
TEST(TaskStorageFileTest, PullSegmentsPersistAcrossReopen) {
    ScopedDbDir dir;
    TaskStorageConfig config;
    config.db_path = dir.db_path().string();
    config.enable_wal_mode = false;

    {
        TaskStorage storage(config);
        ASSERT_TRUE(storage.initialize());
        ASSERT_TRUE(storage.upsert_pull_segment("9", 0, 4096, "src-a"));
        ASSERT_TRUE(storage.upsert_pull_segment("9", 4096, 1024, "src-b"));
    }
    // 新连接（模拟重启恢复）：位图原样读回
    TaskStorage reopened(config);
    ASSERT_TRUE(reopened.initialize());
    const auto rows = reopened.load_pull_segments("9");
    ASSERT_EQ(2u, rows.size());
    EXPECT_EQ(std::uint64_t{0}, rows[0].offset);
    EXPECT_EQ("src-a", rows[0].source);
    EXPECT_EQ(std::uint64_t{4096}, rows[1].offset);
    EXPECT_EQ("src-b", rows[1].source);
}

// 第二连接 DROP pull_segments 表后：位图三方法走各自的失败收口
TEST(TaskStorageFileTest, PullSegmentMethodsFailWhenTableDropped) {
    ScopedDbDir dir;
    TaskStorageConfig config;
    config.db_path = dir.db_path().string();
    config.enable_wal_mode = false;
    TaskStorage storage(config);
    ASSERT_TRUE(storage.initialize());
    ASSERT_TRUE(storage.upsert_pull_segment("3", 0, 100, "x"));

    sqlite3* raw = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(dir.db_path().string().c_str(), &raw));
    char* errmsg = nullptr;
    ASSERT_EQ(SQLITE_OK,
              sqlite3_exec(raw, "DROP TABLE pull_segments;", nullptr,
                           nullptr, &errmsg))
        << (errmsg ? errmsg : "");
    sqlite3_free(errmsg);
    sqlite3_close(raw);

    // 先一条查询让 schema cache 失效，其后 upsert/load/clear 命中失败分支
    EXPECT_TRUE(storage.load_pull_segments("3").empty());
    EXPECT_FALSE(storage.upsert_pull_segment("3", 0, 100, "x"));
    EXPECT_FALSE(storage.clear_pull_segments("3"));
    EXPECT_TRUE(storage.load_pull_segments("3").empty());
    EXPECT_NE(std::string::npos, storage.get_last_error().find("no such table"));
}

// ---------------------------------------------------------------------------
// 结构迁移（schema_meta）
// ---------------------------------------------------------------------------

namespace {

/// 临时库路径（每个用例独立，避免 WAL 残留互相干扰）
std::string temp_db_path(const char* tag) {
    namespace fs = std::filesystem;
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = getpid();
#endif
    const auto dir = fs::temp_directory_path();
    const auto name = std::string("falcon-schema-") + tag + "-" +
                      std::to_string(pid) + ".db";
    const auto p = (dir / name).string();
    std::remove(p.c_str());
    return p;
}

/// 以原始 sqlite3 API 建一个「迁移前形态」的库：有 tasks 表、没有 schema_meta。
/// 模拟升级前用户机器上已有的数据库。
void create_legacy_db(const std::string& path) {
    sqlite3* raw = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_open(path.c_str(), &raw));
    const char* ddl =
        "CREATE TABLE tasks ("
        "  id INTEGER PRIMARY KEY, url TEXT NOT NULL, output_path TEXT,"
        "  status INTEGER NOT NULL DEFAULT 0, progress REAL NOT NULL DEFAULT 0.0,"
        "  total_bytes INTEGER NOT NULL DEFAULT 0, downloaded_bytes INTEGER NOT NULL DEFAULT 0,"
        "  speed INTEGER NOT NULL DEFAULT 0, error_message TEXT, options_json TEXT,"
        "  created_at INTEGER NOT NULL, updated_at INTEGER NOT NULL, completed_at INTEGER);"
        "INSERT INTO tasks (id, url, created_at, updated_at) VALUES (7, 'legacy://x', 1, 1);";
    char* errmsg = nullptr;
    ASSERT_EQ(SQLITE_OK, sqlite3_exec(raw, ddl, nullptr, nullptr, &errmsg));
    sqlite3_free(errmsg);
    sqlite3_close(raw);
}

} // namespace

/// 新库初始化后应登记到当前 SCHEMA_VERSION，且历史表里有对应行。
TEST(TaskStorageSchemaTest, FreshDatabaseRecordsCurrentVersion) {
    const auto path = temp_db_path("fresh");
    TaskStorageConfig cfg;
    cfg.db_path = path;

    TaskStorage storage(cfg);
    ASSERT_TRUE(storage.initialize());

    EXPECT_EQ(TaskStorage::schema_version, storage.get_schema_version());

    const auto history = storage.schema_migrations();
    ASSERT_EQ(static_cast<std::size_t>(TaskStorage::schema_version), history.size());
    EXPECT_EQ(1, history.front().to_version);
    EXPECT_GT(history.front().applied_at, 0);
    // 迁移历史必须能说明这一步做了什么（schema_meta.description 非空）
    EXPECT_FALSE(history.front().description.empty());

    std::remove(path.c_str());
}

/// 迁移前就有 tasks 表的老库：初始化应补建 schema_meta、逐步升级版本，
/// 并且不动既有数据行。
TEST(TaskStorageSchemaTest, LegacyDatabaseGetsVersionRecordedWithoutLosingRows) {
    const auto path = temp_db_path("legacy");
    ASSERT_NO_FATAL_FAILURE(create_legacy_db(path));

    TaskStorageConfig cfg;
    cfg.db_path = path;

    TaskStorage storage(cfg);
    ASSERT_TRUE(storage.initialize());

    // 版本补录成功
    EXPECT_EQ(TaskStorage::schema_version, storage.get_schema_version());
    ASSERT_EQ(static_cast<std::size_t>(TaskStorage::schema_version), storage.schema_migrations().size());

    // 老数据仍在（迁移只补 schema_meta，不重建 tasks）
    const auto row = storage.get_task(7);
    ASSERT_TRUE(row.has_value());
    EXPECT_EQ("legacy://x", row->url);

    std::remove(path.c_str());
}

/// 重开同一个库：迁移必须幂等，不能重复登记版本，也不能因重跑 DDL 失败。
TEST(TaskStorageSchemaTest, ReopeningIsIdempotent) {
    const auto path = temp_db_path("idem");

    {
        TaskStorageConfig cfg;
        cfg.db_path = path;
        TaskStorage first(cfg);
        ASSERT_TRUE(first.initialize());
        EXPECT_EQ(TaskStorage::schema_version, first.get_schema_version());
    }

    // 第二次打开
    {
        TaskStorageConfig cfg;
        cfg.db_path = path;
        TaskStorage second(cfg);
        ASSERT_TRUE(second.initialize());
        EXPECT_EQ(TaskStorage::schema_version, second.get_schema_version());
        // 每个版本仍然只有一条记录（INSERT OR IGNORE + 跳过已应用步骤）
        EXPECT_EQ(static_cast<std::size_t>(TaskStorage::schema_version), second.schema_migrations().size());
    }

    std::remove(path.c_str());
}

#endif // FALCON_HAS_SQLITE3
