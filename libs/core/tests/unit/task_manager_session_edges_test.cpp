// Core coverage tests for TaskManager::Impl session and rollback edge paths.
// All comments in this file are English by repository convention.

#include <falcon/download_task.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/transfer_session.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::Bytes;
using falcon::BytesPerSecond;
using falcon::DownloadOptions;
using falcon::DownloadTask;
using falcon::FileInfo;
using falcon::IEventListener;
using falcon::IProtocolHandler;
using falcon::ITransferSessionProvider;
using falcon::TaskGeneration;
using falcon::TaskId;
using falcon::TaskKey;
using falcon::TaskManager;
using falcon::TaskManagerConfig;
using falcon::TaskStatus;
using falcon::TransferEventEmitter;
using falcon::TransferEventKind;
using falcon::TransferSession;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;

falcon::TaskManagerConfig quiet_config(const std::string& node_id) {
    falcon::TaskManagerConfig config;
    config.node_id = node_id;
    config.cleanup_interval = std::chrono::seconds{0};
    return config;
}

bool wait_for_status(const DownloadTask::Ptr& task, TaskStatus status) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds{2};
    while (std::chrono::steady_clock::now() < deadline) {
        if (task->status() == status) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds{2});
    }
    return task->status() == status;
}

class LegacyOnlyHandler final : public IProtocolHandler {
public:
    std::string protocol_name() const override { return "legacy-only"; }
    std::vector<std::string> supported_schemes() const override { return {"legacy"}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind("legacy://", 0) == 0;
    }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        return info;
    }
    void download(DownloadTask::Ptr, IEventListener*) override {}
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}
};

enum class SessionBehavior {
    PauseOnReturn,
    ThrowStdWithPause,
    ThrowNonStdException,
    MismatchedIdentity,
    EventStreamEdges,
    ThrowNonStdOnCreate,
};

class ConfigurableSession final : public TransferSession {
public:
    ConfigurableSession(TransferSessionParameters parameters,
                        SessionBehavior behavior,
                        std::shared_ptr<DownloadTask> task)
        : parameters_(std::move(parameters)),
          altered_(parameters_),
          behavior_(behavior),
          task_(std::move(task)) {
        altered_.task = TaskKey{parameters_.task.node_id,
                                parameters_.task.task_id + 1000u};
    }

    const TransferSessionParameters& parameters() const noexcept override {
        return behavior_ == SessionBehavior::MismatchedIdentity ? altered_ : parameters_;
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>&) override {
        switch (behavior_) {
            case SessionBehavior::PauseOnReturn:
                task_->request_pause();
                // Emitting a verification event with no payload clears stored
                // verification metadata through the shared event bridge.
                events.emit(TransferEventKind::Verification, 0, 0, 0);
                break;
            case SessionBehavior::ThrowStdWithPause:
                task_->request_pause();
                throw std::runtime_error("pause interrupted session");
            case SessionBehavior::ThrowNonStdException:
                throw 42;
            case SessionBehavior::EventStreamEdges:
                events.emit(TransferEventKind::Preparing, 0, 0, 0);
                events.emit(TransferEventKind::Verification, 0, 0, 0);
                events.emit(TransferEventKind::Completed, 0, 0);
                break;
            case SessionBehavior::MismatchedIdentity:
            case SessionBehavior::ThrowNonStdOnCreate:
                break;
        }
    }

private:
    TransferSessionParameters parameters_;
    TransferSessionParameters altered_;
    SessionBehavior behavior_;
    std::shared_ptr<DownloadTask> task_;
};

class ConfigurableHandler final : public IProtocolHandler,
                                  public ITransferSessionProvider {
public:
    ConfigurableHandler(SessionBehavior behavior, std::shared_ptr<DownloadTask> task)
        : behavior_(behavior), task_(std::move(task)) {}

    std::string protocol_name() const override { return "configurable"; }
    std::vector<std::string> supported_schemes() const override { return {"memory"}; }
    bool can_handle(const std::string&) const override { return true; }
    FileInfo get_file_info(const std::string& url, const DownloadOptions&) override {
        FileInfo info;
        info.url = url;
        return info;
    }
    void download(DownloadTask::Ptr, IEventListener*) override {}
    void pause(DownloadTask::Ptr) override {}
    void resume(DownloadTask::Ptr, IEventListener*) override {}
    void cancel(DownloadTask::Ptr) override {}

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) override {
        if (behavior_ == SessionBehavior::ThrowNonStdOnCreate) throw 99;
        return std::make_unique<ConfigurableSession>(parameters, behavior_, task_);
    }

private:
    SessionBehavior behavior_;
    std::shared_ptr<DownloadTask> task_;
};

void run_session_behavior(SessionBehavior behavior,
                          const std::string& node_id,
                          TaskId id) {
    TaskManager manager(quiet_config(node_id));
    manager.start();
    auto task = std::make_shared<DownloadTask>(id, "memory://edges", DownloadOptions{});
    task->set_handler(std::make_shared<ConfigurableHandler>(behavior, task));
    ASSERT_EQ(manager.add_task(task), id);
    ASSERT_TRUE(manager.start_task(id));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    manager.stop();
}

}  // namespace

TEST(TaskManagerSessionEdgesTest, DiscardRejectsUnknownAndQueuedTasks) {
    TaskManager manager(quiet_config("discard-edges"));
    EXPECT_FALSE(manager.discard_unstarted_task(999));

    // Without start(), enqueue_task leaves the task in queued_tasks_ so the
    // rollback guard must refuse the queued entry.
    auto task = std::make_shared<DownloadTask>(7, "memory://queued", DownloadOptions{});
    ASSERT_EQ(manager.add_task(task), 7U);
    ASSERT_TRUE(manager.start_task(7));
    EXPECT_FALSE(manager.discard_unstarted_task(7));
    EXPECT_EQ(task->status(), TaskStatus::Pending);
}

TEST(TaskManagerSessionEdgesTest, StatisticsCountsPreparingTasks) {
    TaskManager manager(quiet_config("preparing-stats"));
    auto task = std::make_shared<DownloadTask>(11, "memory://preparing", DownloadOptions{});
    ASSERT_EQ(manager.add_task(task), 11U);
    task->set_status(TaskStatus::Preparing);
    const auto stats = manager.get_statistics();
    EXPECT_EQ(stats.total_tasks, 1U);
    EXPECT_EQ(stats.downloading_tasks, 1U);
    EXPECT_EQ(stats.pending_tasks, 0U);
}

TEST(TaskManagerSessionEdgesTest, LoadStateRejectsMismatchedCheckpointVersion) {
    const auto path = std::filesystem::temp_directory_path() /
                      "falcon-task-manager-bad-checkpoint-version.state";
    {
        std::ofstream out(path, std::ios::binary);
        out << "falcon_task_state 5 999\n";
    }
    TaskManager manager(quiet_config("checkpoint-version"));
    EXPECT_FALSE(manager.load_state(path.string()));
    std::filesystem::remove(path);
}

TEST(TaskManagerSessionEdgesTest, LegacyOnlyHandlerFailsAsUnsupportedProtocol) {
    TaskManager manager(quiet_config("legacy-only"));
    manager.start();
    auto task = std::make_shared<DownloadTask>(21, "legacy://file", DownloadOptions{});
    task->set_handler(std::make_shared<LegacyOnlyHandler>());
    ASSERT_EQ(manager.add_task(task), 21U);
    ASSERT_TRUE(manager.start_task(21));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    EXPECT_NE(task->error_message().find("does not provide a TransferSession"),
              std::string::npos);
    manager.stop();
}

TEST(TaskManagerSessionEdgesTest, MismatchedSessionIdentityFailsTask) {
    TaskManager manager(quiet_config("identity-mismatch-check"));
    manager.start();
    auto task = std::make_shared<DownloadTask>(32, "memory://identity", DownloadOptions{});
    task->set_handler(std::make_shared<ConfigurableHandler>(
        SessionBehavior::MismatchedIdentity, task));
    ASSERT_EQ(manager.add_task(task), 32U);
    ASSERT_TRUE(manager.start_task(32));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    EXPECT_NE(task->error_message().find("does not match its task attempt"),
              std::string::npos);
    manager.stop();
}

TEST(TaskManagerSessionEdgesTest, PauseOnReturnEmitsPausedAndClearsVerification) {
    TaskManager manager(quiet_config("pause-return"));
    manager.start();
    auto task = std::make_shared<DownloadTask>(41, "memory://pause", DownloadOptions{});
    task->set_handler(std::make_shared<ConfigurableHandler>(
        SessionBehavior::PauseOnReturn, task));
    ASSERT_EQ(manager.add_task(task), 41U);
    ASSERT_TRUE(manager.start_task(41));
    EXPECT_TRUE(wait_for_status(task, TaskStatus::Paused));
    EXPECT_FALSE(task->get_verification().has_value());
    manager.stop();
}

TEST(TaskManagerSessionEdgesTest, StdExceptionDuringPauseEmitsPaused) {
    TaskManager manager(quiet_config("pause-throw"));
    manager.start();
    auto task = std::make_shared<DownloadTask>(42, "memory://pause-throw", DownloadOptions{});
    task->set_handler(std::make_shared<ConfigurableHandler>(
        SessionBehavior::ThrowStdWithPause, task));
    ASSERT_EQ(manager.add_task(task), 42U);
    ASSERT_TRUE(manager.start_task(42));
    EXPECT_TRUE(wait_for_status(task, TaskStatus::Paused));
    manager.stop();
}

TEST(TaskManagerSessionEdgesTest, NonStdSessionExceptionUsesUnknownFailurePath) {
    TaskManager manager(quiet_config("unknown-failure"));
    manager.start();
    auto task = std::make_shared<DownloadTask>(43, "memory://unknown", DownloadOptions{});
    task->set_handler(std::make_shared<ConfigurableHandler>(
        SessionBehavior::ThrowNonStdException, task));
    ASSERT_EQ(manager.add_task(task), 43U);
    ASSERT_TRUE(manager.start_task(43));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    manager.stop();
}

TEST(TaskManagerSessionEdgesTest, NonStdCreateExceptionUsesUnknownHandlerFailure) {
    TaskManager manager(quiet_config("unknown-handler"));
    manager.start();
    auto task = std::make_shared<DownloadTask>(44, "memory://unknown-handler", DownloadOptions{});
    task->set_handler(std::make_shared<ConfigurableHandler>(
        SessionBehavior::ThrowNonStdOnCreate, task));
    ASSERT_EQ(manager.add_task(task), 44U);
    ASSERT_TRUE(manager.start_task(44));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{2}));
    EXPECT_EQ(task->status(), TaskStatus::Failed);
    manager.stop();
}

TEST(TaskManagerSessionEdgesTest, PreparingAndClearVerificationEventsApplySafely) {
    run_session_behavior(SessionBehavior::EventStreamEdges, "event-edges", 51);
}
