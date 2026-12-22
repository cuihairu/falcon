#include "daemon/daemon_lifecycle.hpp"
#include "daemon/task_recovery_service.hpp"

#include <falcon/exceptions.hpp>
#include <falcon/legacy_test_session.hpp>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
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
        if (task) task->set_status(falcon::TaskStatus::Completed);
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
    const auto result = recovery.recover();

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
    const auto result = recovery.recover();

    EXPECT_EQ(result.terminal_skipped, 1u);
    EXPECT_EQ(result.invalid_completed, 0u);
    EXPECT_EQ(storage.get_task(31)->status, falcon::TaskStatus::Completed);
    std::error_code ec;
    std::filesystem::remove(output, ec);
}

#endif // FALCON_HAS_SQLITE3

} // namespace
