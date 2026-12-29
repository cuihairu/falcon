#include "daemon/daemon_lifecycle.hpp"
#include "daemon/task_recovery_service.hpp"
#ifdef FALCON_HAS_SQLITE3
#include "storage/task_checkpoint_writer.hpp"
#include "application/download_task_service.hpp"
#include "application/task_file_repository.hpp"
#include <sqlite3.h>
#endif

#include <falcon/exceptions.hpp>
#include "legacy_test_session.hpp"
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <future>
#include <memory>
#include <thread>
#include <vector>

namespace {

TEST(DaemonLifecycleTest, ShutdownRunsHooksInDependencyOrderOnlyOnce) {
    std::vector<int> order;
    falcon::daemon::DaemonLifecycle lifecycle({
        [&] { order.push_back(1); },
        [&] { order.push_back(2); },
        [&] { order.push_back(3); },
        [&] { order.push_back(4); },
        [&] { order.push_back(5); },
        [&] { order.push_back(6); },
    });

    std::thread first([&] { lifecycle.shutdown(); });
    std::thread second([&] { lifecycle.shutdown(); });
    first.join();
    second.join();

    EXPECT_EQ(order, (std::vector<int>{1, 2, 3, 4, 5, 6}));
}

#ifdef FALCON_HAS_SQLITE3

class TestProtocolHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<TestProtocolHandler> {
public:
    std::promise<void> entered;
    std::promise<void> release;
    std::string protocol_name() const override { return "recovery-test"; }
    std::vector<std::string> supported_schemes() const override { return {"test"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("test://", 0) == 0;
    }
    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "recovered.bin";
        info.total_size = 1;
        return info;
    }
    void download(falcon::DownloadTask::Ptr task,
                  falcon::IEventListener*) override {
        if (!task) return;
        if (task->url() == "test://hold") {
            entered.set_value();
            release.get_future().wait_for(std::chrono::seconds(5));
        }
        if (task->url() == "test://fail-fast") throw std::runtime_error("instant failure");
        if (task->url() == "test://complete-fast") {
            std::ofstream(task->output_path(), std::ios::binary) << "x";
            task->update_progress(1, 1, 0);
        }
        task->set_status(falcon::TaskStatus::Completed);
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr,
                falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}
};

falcon::daemon::TaskRecord task_record(falcon::TaskId id,
                                       falcon::TaskStatus status,
                                       const std::string& url) {
    falcon::daemon::TaskRecord record;
    record.id = id;
    record.url = url;
    record.output_path = "recovered/" + std::to_string(id) + ".bin";
    record.status = status;
    const auto now = std::chrono::system_clock::now();
    record.created_at = now;
    record.updated_at = now;
    return record;
}

TEST(TaskRecoveryServiceTest, RestoresOnlyNonTerminalTasksAndPreservesIds) {
    falcon::daemon::TaskStorage storage;
    ASSERT_TRUE(storage.initialize());
    ASSERT_EQ(storage.create_task(task_record(11, falcon::TaskStatus::Paused,
                                              "test://paused")), 11u);
    ASSERT_EQ(storage.create_task(task_record(12, falcon::TaskStatus::Completed,
                                              "test://completed")), 12u);
    ASSERT_EQ(storage.create_task(task_record(13, falcon::TaskStatus::Downloading,
                                              "test://active")), 13u);
    ASSERT_EQ(storage.create_task(task_record(14, falcon::TaskStatus::Cancelled,
                                              "test://cancelled")), 14u);
    ASSERT_EQ(storage.create_task(task_record(15, falcon::TaskStatus::Pending,
                                              "unsupported://task")), 15u);
    ASSERT_EQ(storage.create_task(task_record(16, falcon::TaskStatus::Pending,
                                              "test://pending")), 16u);

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    falcon::daemon::TaskRecoveryService recovery(engine, storage);
    auto result = recovery.restore();
    EXPECT_EQ(result.started, 0u);
    recovery.schedule(result);

    EXPECT_EQ(result.stored, 6u);
    EXPECT_EQ(result.terminal_skipped, 1u);
    EXPECT_EQ(result.invalid_completed, 1u);
    EXPECT_EQ(result.restored, 3u);
    EXPECT_EQ(result.paused, 1u);
    EXPECT_EQ(result.started, 1u);
    ASSERT_EQ(result.restore_failures.size(), 1u);
    EXPECT_EQ(result.restore_failures.front(), 15u);
    EXPECT_TRUE(result.start_failures.empty());

    const auto paused = engine.get_task(11);
    ASSERT_NE(paused, nullptr);
    EXPECT_EQ(paused->status(), falcon::TaskStatus::Paused);
    EXPECT_EQ(paused->output_path(), "recovered/11.bin");
    const auto pending = engine.get_task(16);
    ASSERT_NE(pending, nullptr);
    EXPECT_EQ(pending->status(), falcon::TaskStatus::Pending);
    EXPECT_EQ(engine.get_task(12), nullptr);
    ASSERT_TRUE(storage.get_task(12).has_value());
    EXPECT_EQ(storage.get_task(12)->status, falcon::TaskStatus::Failed);
    EXPECT_EQ(engine.get_task(14), nullptr);
    EXPECT_EQ(engine.add_task("test://new-task")->id(), 17u);
}

TEST(TaskRecoveryServiceTest, KeepsCompletedTaskOnlyWhenOutputExistsAndMatchesSize) {
    falcon::daemon::TaskStorage storage;
    ASSERT_TRUE(storage.initialize());
    auto record = task_record(31, falcon::TaskStatus::Completed, "test://done");
    const auto output = std::filesystem::temp_directory_path() /
        "falcon_completed_recovery_31.bin";
    record.output_path = output.string();
    record.total_bytes = 3;
    {
        std::ofstream file(output, std::ios::binary | std::ios::trunc);
        file << "abc";
    }
    ASSERT_EQ(storage.create_task(record), 31u);

    falcon::DownloadEngine engine;
    falcon::daemon::TaskRecoveryService recovery(engine, storage);
    auto result = recovery.restore();
    EXPECT_EQ(result.started, 0u);
    recovery.schedule(result);

    EXPECT_EQ(result.terminal_skipped, 1u);
    EXPECT_EQ(result.invalid_completed, 0u);
    EXPECT_EQ(storage.get_task(31)->status, falcon::TaskStatus::Completed);
    std::error_code ec;
    std::filesystem::remove(output, ec);
}

class CheckpointTest : public ::testing::Test {
protected:
    using Storage = falcon::daemon::TaskStorage;
    using Writer = falcon::daemon::TaskCheckpointWriter;
    using Status = falcon::TaskStatus;
    using Recovery = falcon::daemon::TaskRecoveryService;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() /
        ("falcon-checkpoint-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    falcon::daemon::TaskStorageConfig config;
    void SetUp() override {
        ASSERT_TRUE(std::filesystem::create_directories(dir));
        config.db_path = (dir / "tasks.db").string();
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    falcon::daemon::TaskRecord record(falcon::TaskId id, Status state,
                                      const std::string& url) {
        auto row = task_record(id, state, url);
        row.output_path = (dir / (std::to_string(id) + ".bin")).string();
        return row;
    }
};

TEST_F(CheckpointTest, RestoresAfterAssemblyAndNeverRestartsImmediateTerminalTasks) {
    {
        Storage db(config);
        ASSERT_TRUE(db.initialize());
        auto active = record(41, Status::Downloading, "test://complete-fast");
        active.generation = 8;
        active.revision = 31;
        ASSERT_EQ(db.create_task(active), 41u);
        auto queued = record(42, Status::Pending, "test://fail-fast");
        queued.run_requested = true;
        ASSERT_EQ(db.create_task(queued), 42u);
        ASSERT_EQ(db.create_task(record(43, Status::Pending, "test://idle")), 43u);
        ASSERT_EQ(db.create_task(record(44, Status::Paused, "test://paused")), 44u);
        auto writer = std::make_shared<Writer>(db);
        falcon::EngineConfig cfg;
        cfg.checkpoint_sink = writer;
        falcon::DownloadEngine engine(cfg);
        engine.register_handler(std::make_unique<TestProtocolHandler>());
        Recovery recovery(engine, db);
        auto plan = recovery.restore();
        ASSERT_EQ(plan.ready_to_start.size(), 2u);
        EXPECT_EQ(engine.get_task(41)->generation(), 8u);
        EXPECT_EQ(engine.get_task(42)->status(), Status::Pending);
        recovery.schedule(plan);
        recovery.schedule(plan);
        EXPECT_EQ(plan.started, 2u);
        engine.get_task(41)->wait();
        engine.get_task(42)->wait();
        ASSERT_TRUE(writer->drain(std::chrono::seconds(3)));
        EXPECT_EQ(db.get_task(41)->status, Status::Completed);
        EXPECT_EQ(db.get_task(41)->generation, 9u);
        EXPECT_EQ(db.get_task(41)->downloaded_bytes, 1u);
        EXPECT_EQ(db.get_task(42)->status, Status::Failed);
        EXPECT_EQ(db.get_task(42)->error_message, "instant failure");
        EXPECT_EQ(db.get_task(43)->status, Status::Pending);
        EXPECT_EQ(db.get_task(44)->status, Status::Paused);
        writer->shutdown();
    }
    Storage reopened(config);
    ASSERT_TRUE(reopened.initialize());
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    auto plan = Recovery(engine, reopened).restore();
    EXPECT_EQ(plan.terminal_skipped, 2u);
    EXPECT_TRUE(plan.ready_to_start.empty());
    EXPECT_EQ(plan.paused, 1u);
    EXPECT_EQ(plan.restored, 2u);
}

TEST_F(CheckpointTest, LateAndDuplicateObservationsCannotReplaceCancellation) {
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    ASSERT_EQ(db.create_task(record(51, Status::Pending, "test://stop")), 51u);
    auto writer = std::make_shared<Writer>(db);
    auto task = std::make_shared<falcon::DownloadTask>(51, "test://stop", falcon::DownloadOptions{});
    task->bind_checkpoint_sink(writer, "node");
    const auto first = task->begin_attempt();
    ASSERT_TRUE(task->set_status(first, Status::Downloading));
    ASSERT_TRUE(task->update_progress(first, 10, 50, 100));
    auto stale = task->snapshot("node");
    ASSERT_TRUE(task->pause());
    ASSERT_TRUE(task->prepare_restart_from_pause());
    EXPECT_FALSE(task->set_error(first, "obsolete"));
    EXPECT_FALSE(task->set_status(first, Status::Failed));
    EXPECT_FALSE(task->set_status(first, Status::Cancelled));
    EXPECT_FALSE(task->update_progress(first, 50, 50, 100));
    const auto second = task->begin_attempt();
    ASSERT_TRUE(task->set_status(second, Status::Downloading));
    ASSERT_FALSE(task->update_progress(first, 50, 50, 100));
    ASSERT_TRUE(task->update_progress(second, 17, 50, 100));
    auto earlier = task->snapshot("node");
    ASSERT_TRUE(task->cancel());
    ASSERT_TRUE(writer->drain(std::chrono::seconds(3)));
    stale.revision = 999;
    for (const auto& v : {stale, earlier, task->snapshot("node")}) {
        EXPECT_EQ(db.commit_checkpoint(v), Storage::CommitResult::Superseded);
    }
    Storage reopened(config);
    ASSERT_TRUE(reopened.initialize());
    const auto stored = reopened.get_task(51);
    ASSERT_TRUE(stored);
    EXPECT_EQ(stored->generation, second);
    EXPECT_EQ(stored->status, task->status());
    EXPECT_EQ(stored->status, Status::Cancelled);
    EXPECT_EQ(stored->downloaded_bytes, 17u);
    EXPECT_FALSE(stored->run_requested);
}

TEST_F(CheckpointTest, DelayedWriteReportsOutstandingThenPersistsExactPauseBytes) {
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    ASSERT_EQ(db.create_task(record(52, Status::Pending, "test://pause")), 52u);
    sqlite3* blocker = nullptr;
    ASSERT_EQ(sqlite3_open(config.db_path.c_str(), &blocker), SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> handle(blocker, sqlite3_close);
    ASSERT_EQ(sqlite3_exec(blocker, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr), SQLITE_OK);
    auto writer = std::make_shared<Writer>(db);
    auto task = std::make_shared<falcon::DownloadTask>(52, "test://pause", falcon::DownloadOptions{});
    task->bind_checkpoint_sink(writer, "node");
    task->set_status(Status::Downloading);
    for (unsigned i = 0; i < 20000; ++i) task->update_progress(i, 30000, 1);
    ASSERT_TRUE(task->pause());
    EXPECT_FALSE(writer->drain(std::chrono::milliseconds(10)));
    EXPECT_EQ(writer->outstanding().count(52), 1u);
    ASSERT_EQ(sqlite3_exec(blocker, "COMMIT", nullptr, nullptr, nullptr), SQLITE_OK);
    ASSERT_TRUE(writer->drain(std::chrono::seconds(3)));
    writer->shutdown();
    Storage reopened(config);
    ASSERT_TRUE(reopened.initialize());
    ASSERT_EQ(reopened.get_task(52)->status, Status::Paused);
    EXPECT_EQ(reopened.get_task(52)->downloaded_bytes, 19999u);
}

TEST_F(CheckpointTest, SaturatedNotificationsDoNotDelayErrorsOrTerminalCheckpoints) {
    struct SlowConsumer final : falcon::IEventListener {
        std::promise<void> entered, release;
        std::atomic<bool> first{true};
        void on_status_changed(falcon::TaskId, Status, Status) override {
            if (!first.exchange(false)) return;
            entered.set_value();
            release.get_future().wait_for(std::chrono::seconds(5));
        }
    } slow;
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    auto writer = std::make_shared<Writer>(db);
    falcon::EngineConfig cfg;
    cfg.checkpoint_sink = writer;
    falcon::DownloadEngine engine(cfg);
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    for (unsigned id : {61, 62}) {
        ASSERT_EQ(db.create_task(record(id, Status::Pending, "test://busy")), id);
    }
    Recovery(engine, db).restore();
    auto a = engine.get_task(61);
    auto b = engine.get_task(62);
    ASSERT_TRUE(a && b);
    engine.add_listener(&slow);
    a->set_status(Status::Downloading);
    ASSERT_EQ(slow.entered.get_future().wait_for(std::chrono::seconds(2)),
              std::future_status::ready);
    b->set_status(Status::Downloading);
    // Final byte notifications bypass progress throttling. Alternating IDs
    // also prevents adjacent-event merging in the 10,000 entry UI queue.
    for (int i = 1; i <= 11000; ++i) {
        a->update_progress(i, i, 0);
        b->update_progress(i, i, 0);
    }
    a->set_error("write failed");
    b->set_error("read failed");
    b->set_status(Status::Failed);
    a->set_status(Status::Failed);
    EXPECT_TRUE(writer->drain(std::chrono::seconds(2)));
    Storage restarted(config);
    ASSERT_TRUE(restarted.initialize());
    EXPECT_EQ(restarted.get_task(61)->status, Status::Failed);
    EXPECT_EQ(restarted.get_task(61)->error_message, "write failed");
    EXPECT_EQ(restarted.get_task(62)->status, Status::Failed);
    EXPECT_EQ(restarted.get_task(62)->error_message, "read failed");
    EXPECT_EQ(restarted.get_task(62)->downloaded_bytes, 11000u);
    slow.release.set_value();
    engine.remove_listener(&slow);
}

TEST_F(CheckpointTest, FailureRemainsVisibleUntilANewerSnapshotIsDurable) {
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    ASSERT_EQ(db.create_task(record(81, Status::Pending, "test://error")), 81u);
    sqlite3* handle = nullptr;
    ASSERT_EQ(sqlite3_open(config.db_path.c_str(), &handle), SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> blocker(handle, sqlite3_close);
    ASSERT_EQ(sqlite3_exec(handle, "CREATE TRIGGER reject_write BEFORE UPDATE ON tasks "
        "BEGIN SELECT RAISE(ABORT,'test failure'); END", nullptr, nullptr, nullptr), SQLITE_OK);
    auto writer = std::make_shared<Writer>(db);
    auto task = std::make_shared<falcon::DownloadTask>(81, "test://error", falcon::DownloadOptions{});
    task->bind_checkpoint_sink(writer, "node");
    task->set_status(Status::Downloading);
    EXPECT_FALSE(writer->drain(std::chrono::seconds(2)));
    EXPECT_EQ(writer->outstanding().count(81), 1u);
    EXPECT_EQ(db.get_task(81)->status, Status::Pending);
    ASSERT_EQ(sqlite3_exec(handle, "DROP TRIGGER reject_write", nullptr, nullptr, nullptr), SQLITE_OK);
    EXPECT_TRUE(task->pause());
    EXPECT_TRUE(writer->drain(std::chrono::seconds(2)));
    EXPECT_TRUE(writer->outstanding().empty());
    EXPECT_EQ(db.get_task(81)->status, Status::Paused);
}

TEST_F(CheckpointTest, SnapshotAtCapacityPreservesOnlyRunnableIntentAndShutdownWaitsForWorker) {
    namespace app = falcon::daemon::application;
    auto crash = config;
    crash.db_path = (dir / "crash.db").string();
    falcon::TaskId held, queued, delayed, paused;
    {
        Storage db(config);
        ASSERT_TRUE(db.initialize());
        auto writer = std::make_shared<Writer>(db);
        falcon::EngineConfig cfg;
        cfg.max_concurrent_tasks = 1;
        cfg.checkpoint_sink = writer;
        falcon::DownloadEngine engine(cfg);
        auto handler = std::make_unique<TestProtocolHandler>();
        auto* gate = handler.get();
        engine.register_handler(std::move(handler));
        app::DownloadTaskService service(engine, &db);
        auto create = [&](const std::string& name, bool run) {
            falcon::DownloadOptions opts;
            opts.output_directory = dir.string();
            opts.output_filename = name + ".bin";
            return std::get<falcon::TaskId>(service.create_task("test://" + name, opts, run));
        };
        held = create("hold", true);
        ASSERT_EQ(gate->entered.get_future().wait_for(std::chrono::seconds(2)),
                  std::future_status::ready);
        queued = create("complete-fast", true);
        delayed = create("later", false);
        paused = create("pause", true);
        ASSERT_TRUE(engine.pause_task(paused));
        ASSERT_TRUE(writer->drain(std::chrono::seconds(2)));
        ASSERT_EQ(db.get_task(queued)->status, Status::Pending);
        ASSERT_TRUE(db.get_task(queued)->run_requested);
        ASSERT_FALSE(db.get_task(delayed)->run_requested);
        ASSERT_FALSE(db.get_task(paused)->run_requested);
        // Take the DB as seen by a process killed without any shutdown hooks.
        sqlite3* raw = nullptr;
        ASSERT_EQ(sqlite3_open(config.db_path.c_str(), &raw), SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> db_handle(raw, sqlite3_close);
        sqlite3* target = nullptr;
        ASSERT_EQ(sqlite3_open(crash.db_path.c_str(), &target), SQLITE_OK);
        std::unique_ptr<sqlite3, decltype(&sqlite3_close)> target_handle(target, sqlite3_close);
        auto* copy = sqlite3_backup_init(target, "main", raw, "main");
        ASSERT_NE(copy, nullptr);
        const auto copy_rc = sqlite3_backup_step(copy, -1);
        ASSERT_EQ(sqlite3_backup_finish(copy), SQLITE_OK);
        ASSERT_EQ(copy_rc, SQLITE_DONE);
        auto late = engine.drain_for_shutdown(std::chrono::milliseconds(15));
        EXPECT_EQ(late, (std::vector<falcon::TaskId>{held}));
        EXPECT_FALSE(engine.resume_task(paused));
        gate->release.set_value();
        EXPECT_TRUE(engine.drain_for_shutdown(std::chrono::seconds(3)).empty());
        ASSERT_TRUE(writer->drain(std::chrono::seconds(2)));
        EXPECT_EQ(db.get_task(held)->status, Status::Paused);
        writer->shutdown();
    }
    Storage restarted(crash);
    ASSERT_TRUE(restarted.initialize());
    falcon::DownloadEngine engine;
    auto handler = std::make_unique<TestProtocolHandler>();
    handler->release.set_value();
    engine.register_handler(std::move(handler));
    Recovery recovery(engine, restarted);
    auto plan = recovery.restore();
    ASSERT_EQ(plan.ready_to_start.size(), 2u);
    recovery.schedule(plan);
    ASSERT_EQ(plan.started, 2u);
    ASSERT_TRUE(engine.get_task(queued));
    engine.get_task(queued)->wait();
    EXPECT_EQ(engine.get_task(queued)->status(), Status::Completed);
    EXPECT_EQ(engine.get_task(delayed)->status(), Status::Paused);
    EXPECT_EQ(engine.get_task(paused)->status(), Status::Paused);
}

TEST_F(CheckpointTest, RecoveryIsolatesMissingCredentials) {
    {
        Storage db(config);
        ASSERT_TRUE(db.initialize());
        auto row = record(203, Status::Paused, "test://missing");
        row.options.proxy_password = "test-password";
        ASSERT_EQ(db.create_task(row), row.id);
        ASSERT_EQ(db.create_task(record(204, Status::Paused, "test://healthy")), 204u);
    }
    config.credential_store_path = (dir / "empty.db").string();
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<TestProtocolHandler>());
    auto result = Recovery(engine, db).restore();
    EXPECT_EQ(result.restore_failures, (std::vector<falcon::TaskId>{203}));
    EXPECT_EQ(result.restored, 1u);
    EXPECT_NE(engine.get_task(204), nullptr);
}

TEST_F(CheckpointTest, RelocationNeverReplacesFileCreatedAfterValidation) {
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    auto row = record(205, Status::Completed, "test://conflict");
    std::ofstream(row.output_path) << "source";
    ASSERT_EQ(db.create_task(row), row.id);
    falcon::DownloadEngine engine;
    auto repo = falcon::daemon::application::make_file_repository(engine, &db);
    repo.begin = [begin = repo.begin](const falcon::FileChange& change) {
        if (!begin(change)) return false;
        std::ofstream(change.target) << "other";
        return true;
    };
    falcon::TaskFileService files(engine, std::move(repo));
    EXPECT_TRUE(files.relocate(row.id, "other.bin", false).has_value());
    EXPECT_TRUE(std::filesystem::exists(row.output_path));
    EXPECT_EQ(std::filesystem::file_size(dir / "other.bin"), 5u);
    EXPECT_TRUE(db.pending_file_changes().empty());
}

TEST_F(CheckpointTest, FileChangeDatabaseFailureRestoresOutputAndDoesNotReportSuccess) {
    Storage db(config);
    ASSERT_TRUE(db.initialize());
    falcon::DownloadEngine engine;
    falcon::TaskFileService files(engine,
        falcon::daemon::application::make_file_repository(engine, &db));
    auto row = record(201, Status::Completed, "test://rename");
    std::ofstream(row.output_path, std::ios::binary) << "payload";
    ASSERT_EQ(db.create_task(row), row.id);
    sqlite3* raw = nullptr;
    ASSERT_EQ(sqlite3_open(config.db_path.c_str(), &raw), SQLITE_OK);
    std::unique_ptr<sqlite3, decltype(&sqlite3_close)> guard(raw, sqlite3_close);
    ASSERT_EQ(sqlite3_exec(raw, "CREATE TRIGGER block_output BEFORE UPDATE OF output_path ON tasks "
        "BEGIN SELECT RAISE(ABORT,'output rejected'); END", nullptr, nullptr, nullptr), SQLITE_OK);
    const auto error = files.relocate(row.id, "other.bin", false);
    ASSERT_TRUE(error);
    EXPECT_EQ(error->kind, falcon::FileFailure::Persistence);
    EXPECT_TRUE(std::filesystem::exists(row.output_path));
    EXPECT_FALSE(std::filesystem::exists(dir / "other.bin"));
    EXPECT_EQ(db.get_task(row.id)->output_path, row.output_path);
    EXPECT_TRUE(db.pending_file_changes().empty());
}

TEST_F(CheckpointTest, FailedMoveCompensationKeepsBothPathsForRecovery) {
    auto row = record(202, Status::Completed, "test://move");
    row.total_bytes = 7;
    std::ofstream(row.output_path, std::ios::binary) << "payload";
    const auto dest = dir / "moved";
    const auto file = dest / std::filesystem::path(row.output_path).filename();
    {
        Storage db(config);
        ASSERT_TRUE(db.initialize());
        ASSERT_EQ(db.create_task(row), row.id);
        falcon::DownloadEngine engine;
        auto repo = falcon::daemon::application::make_file_repository(engine, &db);
        repo.finish = [](const falcon::FileChange& change, bool moved) {
            if (moved) std::ofstream(change.source) << "unrelated";
            return false;
        };
        falcon::TaskFileService files(engine, std::move(repo));
        auto error = files.relocate(row.id, dest.string(), true);
        ASSERT_TRUE(error);
        EXPECT_EQ(error->kind, falcon::FileFailure::Persistence);
        ASSERT_EQ(db.pending_file_changes().size(), 1u);
        EXPECT_FALSE(db.delete_task(row.id));
        EXPECT_TRUE(files.dispose(row.id, true).has_value());
        EXPECT_TRUE(std::filesystem::exists(file));
    }
    Storage restarted(config);
    ASSERT_TRUE(restarted.initialize());
    falcon::DownloadEngine engine;
    Recovery recovery(engine, restarted);
    const auto ambiguous = recovery.restore();
    EXPECT_EQ(ambiguous.unresolved_files, (std::vector<falcon::TaskId>{row.id}));
    EXPECT_EQ(restarted.get_task(row.id)->status, Status::Completed);
    EXPECT_EQ(std::filesystem::file_size(row.output_path), 9u);
    ASSERT_TRUE(std::filesystem::remove(row.output_path));
    EXPECT_TRUE(recovery.restore().unresolved_files.empty());
    EXPECT_EQ(restarted.get_task(row.id)->output_path, file.string());
    EXPECT_TRUE(restarted.pending_file_changes().empty());
    EXPECT_EQ(std::filesystem::file_size(file), 7u);
}

TEST_F(CheckpointTest, RecoveryReconcilesProcessExitBeforeAndAfterFilesystemMutation) {
    {
        Storage db(config);
        ASSERT_TRUE(db.initialize());
        for (auto id : {203u, 204u}) {
            auto row = record(id, Status::Completed, "test://interrupted");
            row.total_bytes = 1;
            std::ofstream(row.output_path, std::ios::binary) << "x";
            const auto dest = row.output_path + ".moved";
            ASSERT_EQ(db.create_task(row), id);
            ASSERT_TRUE(db.begin_file_change({id, row.output_path, dest, 1}));
            if (id == 204) std::filesystem::rename(row.output_path, dest);
        }
    }
    Storage restarted(config);
    ASSERT_TRUE(restarted.initialize());
    falcon::DownloadEngine engine;
    const auto result = Recovery(engine, restarted).restore();
    EXPECT_TRUE(result.unresolved_files.empty());
    EXPECT_EQ(result.terminal_skipped, 2u);
    EXPECT_TRUE(restarted.pending_file_changes().empty());
    EXPECT_EQ(restarted.get_task(203)->output_path, (dir / "203.bin").string());
    EXPECT_EQ(restarted.get_task(204)->output_path, (dir / "204.bin.moved").string());
}

#endif // FALCON_HAS_SQLITE3

} // namespace
