/**
 * @file app_lifecycle_policy_test.cpp
 * @brief MOB-007 lifecycle transitions, checkpoints and system-owned rebind
 */

#include <falcon/app_lifecycle_policy.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <string>

namespace falcon {
namespace {

struct TempJournal {
    std::filesystem::path path;
    explicit TempJournal(const std::string& name)
        : path(std::filesystem::temp_directory_path() /
               ("mob007-" + name + "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()) + ".journal")) {}
    ~TempJournal() {
        std::error_code ec;
        std::filesystem::remove(path, ec);
    }

private:
    static std::uint64_t next_id() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }
};

void seed_active(MemoryHostTaskStore& store, TaskId id,
                 std::uint64_t bytes = 256) {
    std::string error;
    HostTaskRecord record;
    record.checkpoint.task_id = id;
    record.checkpoint.url = "https://example.invalid/mob007.bin";
    record.checkpoint.output_path = "C:/downloads/mob007.bin";
    record.checkpoint.status = TaskStatus::Downloading;
    record.checkpoint.downloaded_bytes = bytes;
    record.checkpoint.total_bytes = 4096;
    record.generation = 3;
    record.revision = 1;
    record.run_requested = true;
    ASSERT_TRUE(store.save(record, error)) << error;
}

void bind_system_owned(ExternalTaskLinkStore& links, TaskId id,
                       const std::string& external_id) {
    ASSERT_TRUE(links.record_pending_bind(
        id, ExecutionBackendKind::SystemTransferAgent,
        SystemAgentMode::SystemOwned, "local-" + std::to_string(id), 3,
        ExternalLinkUserIntent::Run));
    ASSERT_TRUE(links.bind_external_id(id, external_id, 3));
}

TEST(AppLifecyclePolicyTest, BackgroundPauseResumesOnlyPolicyPausedTasks) {
    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(TempJournal("bg").path);
    seed_active(store, 101);
    seed_active(store, 102);
    AppLifecycleController controller(store, links);

    controller.mark_user_paused(102);
    const auto background = controller.on_event(
        {AppLifecycleState::Background, 1000, 0, false}, {101, 102});
    ASSERT_EQ(background.size(), 2u);
    EXPECT_EQ(background[0].action, LifecycleAction::PauseAndCheckpoint);
    EXPECT_EQ(background[0].reason_code, "background_policy_paused");
    EXPECT_EQ(background[1].action, LifecycleAction::Skip);
    EXPECT_EQ(background[1].reason_code, "user_paused_kept_paused");

    const auto foreground = controller.on_event(
        {AppLifecycleState::Foreground, 2000, 0, false}, {101, 102});
    ASSERT_EQ(foreground.size(), 2u);
    EXPECT_EQ(foreground[0].action, LifecycleAction::Resume);
    EXPECT_EQ(foreground[0].reason_code, "policy_pause_resumed");
    EXPECT_EQ(foreground[1].action, LifecycleAction::Skip);
    EXPECT_EQ(foreground[1].reason_code, "user_paused_kept_paused");
    std::vector<HostTaskRecord> records;
    std::string error;
    ASSERT_TRUE(store.load(records, error));
    ASSERT_EQ(records.size(), 2u);
    EXPECT_TRUE(records[0].run_requested);
    EXPECT_FALSE(records[0].user_paused);
    EXPECT_TRUE(records[1].user_paused);
    EXPECT_FALSE(records[1].run_requested);
}

TEST(AppLifecyclePolicyTest, BackgroundAllowedSavesCheckpointWithoutPause) {
    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(TempJournal("bg-allow").path);
    seed_active(store, 103, 900);
    LifecyclePolicyConfig cfg;
    cfg.allow_background_transfer = true;
    AppLifecycleController controller(store, links, cfg);
    std::string error;
    ASSERT_TRUE(controller.update_checkpoint(103, 1024, 3, error)) << error;

    const auto decisions = controller.on_event(
        {AppLifecycleState::Background, 1500, 0, false}, {103});
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(decisions[0].action, LifecycleAction::SaveCheckpoint);
    EXPECT_EQ(decisions[0].reason_code, "background_checkpoint_saved");
    std::vector<HostTaskRecord> records;
    ASSERT_TRUE(store.load(records, error));
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].checkpoint.status, TaskStatus::Downloading);
    EXPECT_EQ(records[0].checkpoint.downloaded_bytes, 1024u);
    EXPECT_TRUE(records[0].run_requested);
}

TEST(AppLifecyclePolicyTest, BudgetExpiryDistinguishesNativeAndSystemOwned) {
    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(TempJournal("budget").path);
    seed_active(store, 104);
    seed_active(store, 105);
    bind_system_owned(links, 104, "os-task-104");
    AppLifecycleController controller(store, links);

    const auto decisions = controller.on_event(
        {AppLifecycleState::ExecutionBudgetExpired, 3000, 120, false}, {104, 105});
    ASSERT_EQ(decisions.size(), 2u);
    EXPECT_EQ(decisions[0].action, LifecycleAction::SuspendForSystemOwnership);
    EXPECT_EQ(decisions[0].reason_code, "system_owned_handoff");
    EXPECT_EQ(decisions[1].action, LifecycleAction::PauseAndCheckpoint);
    EXPECT_EQ(decisions[1].reason_code, "execution_budget_checkpoint");

    std::vector<HostTaskRecord> records;
    std::string error;
    ASSERT_TRUE(store.load(records, error));
    EXPECT_TRUE(records[0].run_requested);
    EXPECT_FALSE(records[0].user_paused);
    EXPECT_FALSE(records[1].run_requested);
    EXPECT_TRUE(records[1].user_paused);
}

TEST(AppLifecyclePolicyTest, UnscheduledExitCheckpointsAndRebindsSystemOwned) {
    TempJournal journal("rebind");
    std::vector<HostTaskRecord> persisted;
    {
        MemoryHostTaskStore store;
        ExternalTaskLinkStore links(journal.path);
        seed_active(store, 106, 888);
        bind_system_owned(links, 106, "os-task-106");
        AppLifecycleController controller(store, links);
        const auto decisions = controller.on_event(
            {AppLifecycleState::ProcessTerminated, 4000, 0, true}, {106});
        ASSERT_EQ(decisions.size(), 1u);
        EXPECT_EQ(decisions[0].action, LifecycleAction::SaveCheckpoint);
        EXPECT_EQ(decisions[0].reason_code, "system_owned_termination_checkpoint");
        std::string error;
        ASSERT_TRUE(store.load(persisted, error)) << error;
        ASSERT_EQ(persisted.size(), 1u);
        EXPECT_TRUE(persisted[0].run_requested);
        EXPECT_EQ(persisted[0].checkpoint.downloaded_bytes, 888u);
    }
    MemoryHostTaskStore recovered_store;
    ExternalTaskLinkStore recovered_links(journal.path);
    std::string error;
    for (const auto& record : persisted) {
        ASSERT_TRUE(recovered_store.save(record, error)) << error;
    }
    AppLifecycleController recovered(recovered_store, recovered_links);
    const auto rebind = recovered.rebind_after_restart(
        [](const ExternalTaskLink&) {
            return ExternalTaskObservation{true, false, 888};
        });
    ASSERT_EQ(rebind.size(), 1u);
    EXPECT_TRUE(rebind[0].rebound);
    EXPECT_EQ(rebind[0].reason_code, "system_owned_rebound");
    EXPECT_EQ(rebind[0].external_task_id, "os-task-106");
}

TEST(AppLifecyclePolicyTest, PausedOrDisappearedSystemTasksAreNotRebound) {
    TempJournal journal("no-rebind");
    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(journal.path);
    seed_active(store, 107);
    seed_active(store, 108);
    bind_system_owned(links, 107, "os-task-107");
    bind_system_owned(links, 108, "os-task-108");
    AppLifecycleController controller(store, links);
    controller.mark_user_paused(107);

    const auto rebind = controller.rebind_after_restart(
        [](const ExternalTaskLink& link) {
            return ExternalTaskObservation{link.task_id != 108, false, 0};
        });
    ASSERT_EQ(rebind.size(), 2u);
    EXPECT_FALSE(rebind[0].rebound);
    EXPECT_EQ(rebind[0].reason_code, "paused_or_cancelled_not_rebound");
    EXPECT_FALSE(rebind[1].rebound);
    EXPECT_EQ(rebind[1].reason_code, "terminal_or_unowned_link");
}

TEST(AppLifecyclePolicyTest, CheckpointUpdatesRejectStaleGeneration) {
    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(TempJournal("checkpoint").path);
    AppLifecycleController controller(store, links);
    std::string error;
    ASSERT_TRUE(controller.update_checkpoint(109, 512, 3, error)) << error;
    EXPECT_FALSE(controller.update_checkpoint(109, 999, 2, error));
    EXPECT_EQ(error, "stale_generation");
    std::vector<HostTaskRecord> records;
    ASSERT_TRUE(store.load(records, error));
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].checkpoint.downloaded_bytes, 512u);
    EXPECT_EQ(records[0].generation, 3u);
}

class FailingSaveHostTaskStore final : public IHostTaskStore {
public:
    [[nodiscard]] const char* backend_name() const noexcept override {
        return "failing-save";
    }
    bool load(std::vector<HostTaskRecord>& out, std::string& error) override {
        return inner_.load(out, error);
    }
    bool save(const HostTaskRecord&, std::string& error) override {
        error = "disk_full";
        return false;
    }
    bool erase(TaskId task_id, std::string& error) override {
        return inner_.erase(task_id, error);
    }
    bool flush_durable(std::string& error) override {
        return inner_.flush_durable(error);
    }
    MemoryHostTaskStore inner_;
};

TEST(AppLifecyclePolicyTest, EnumNamesAndUserResumeRestorePendingState) {
    EXPECT_STREQ(app_lifecycle_state_name(AppLifecycleState::Foreground), "foreground");
    EXPECT_STREQ(app_lifecycle_state_name(AppLifecycleState::Background), "background");
    EXPECT_STREQ(app_lifecycle_state_name(AppLifecycleState::ExecutionBudgetExpired),
                 "execution_budget_expired");
    EXPECT_STREQ(app_lifecycle_state_name(AppLifecycleState::ProcessTerminated),
                 "process_terminated");
    EXPECT_STREQ(app_lifecycle_state_name(static_cast<AppLifecycleState>(255)), "unknown");

    EXPECT_STREQ(lifecycle_action_name(LifecycleAction::Continue), "continue");
    EXPECT_STREQ(lifecycle_action_name(LifecycleAction::SaveCheckpoint), "save_checkpoint");
    EXPECT_STREQ(lifecycle_action_name(LifecycleAction::PauseAndCheckpoint),
                 "pause_and_checkpoint");
    EXPECT_STREQ(lifecycle_action_name(LifecycleAction::Resume), "resume");
    EXPECT_STREQ(lifecycle_action_name(LifecycleAction::SuspendForSystemOwnership),
                 "suspend_for_system_ownership");
    EXPECT_STREQ(lifecycle_action_name(LifecycleAction::Skip), "skip");
    EXPECT_STREQ(lifecycle_action_name(static_cast<LifecycleAction>(255)), "unknown");

    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(TempJournal("resume").path);
    AppLifecycleController controller(store, links);
    seed_active(store, 110);
    controller.mark_user_paused(110);
    EXPECT_TRUE(controller.is_user_paused(110));
    controller.mark_user_resumed(110);
    EXPECT_FALSE(controller.is_user_paused(110));

    std::string error;
    std::vector<HostTaskRecord> records;
    ASSERT_TRUE(store.load(records, error));
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].checkpoint.status, TaskStatus::Pending);
    EXPECT_FALSE(records[0].user_paused);
    EXPECT_TRUE(records[0].run_requested);
    EXPECT_EQ(records[0].revision, 3u);

    FailingSaveHostTaskStore failing;
    AppLifecycleController failing_controller(failing, links);
    EXPECT_FALSE(failing_controller.update_checkpoint(111, 128, 1, error));
    EXPECT_EQ(error, "disk_full");
}

class FailingFlushHostTaskStore final : public IHostTaskStore {
public:
    [[nodiscard]] const char* backend_name() const noexcept override {
        return "failing-flush";
    }
    bool load(std::vector<HostTaskRecord>& out, std::string& error) override {
        return inner_.load(out, error);
    }
    bool save(const HostTaskRecord& record, std::string& error) override {
        return inner_.save(record, error);
    }
    bool erase(TaskId task_id, std::string& error) override {
        return inner_.erase(task_id, error);
    }
    bool flush_durable(std::string& error) override {
        error = "durable_flush_failed";
        return false;
    }
    MemoryHostTaskStore inner_;
};

class FailingLoadHostTaskStore final : public IHostTaskStore {
public:
    [[nodiscard]] const char* backend_name() const noexcept override {
        return "failing-load";
    }
    bool load(std::vector<HostTaskRecord>&, std::string& error) override {
        error = "load_failed";
        return false;
    }
    bool save(const HostTaskRecord&, std::string&) override { return false; }
    bool erase(TaskId, std::string&) override { return false; }
    bool flush_durable(std::string& error) override {
        error = "load_failed";
        return false;
    }
};

TEST(AppLifecyclePolicyTest, UnstoredActiveTaskBudgetExpiryAndTerminationAreCheckpointed) {
    MemoryHostTaskStore store;
    ExternalTaskLinkStore links(TempJournal("unstored").path);
    AppLifecycleController controller(store, links);

    const auto created = controller.on_event(
        {AppLifecycleState::Background, 1000, 0, false}, {777});
    ASSERT_EQ(created.size(), 1u);
    EXPECT_EQ(created[0].action, LifecycleAction::PauseAndCheckpoint);
    EXPECT_EQ(created[0].reason_code, "background_policy_paused");
    std::vector<HostTaskRecord> records;
    std::string error;
    ASSERT_TRUE(store.load(records, error));
    ASSERT_EQ(records.size(), 1u);
    EXPECT_EQ(records[0].checkpoint.task_id, 777u);

    controller.mark_user_paused(777);
    const auto budget = controller.on_event(
        {AppLifecycleState::ExecutionBudgetExpired, 1100, 0, false}, {777});
    ASSERT_EQ(budget.size(), 1u);
    EXPECT_EQ(budget[0].action, LifecycleAction::Skip);
    EXPECT_EQ(budget[0].reason_code, "user_paused_kept_paused");

    controller.mark_user_resumed(777);
    const auto terminated = controller.on_event(
        {AppLifecycleState::ProcessTerminated, 1200, 0, false}, {777});
    ASSERT_EQ(terminated.size(), 1u);
    EXPECT_EQ(terminated[0].action, LifecycleAction::PauseAndCheckpoint);
    EXPECT_EQ(terminated[0].reason_code, "unscheduled_exit_checkpoint");
}

TEST(AppLifecyclePolicyTest, StoreSaveFlushAndRebindLoadFailuresAreReported) {
    ExternalTaskLinkStore links(TempJournal("store-failures").path);

    FailingSaveHostTaskStore save_failure;
    seed_active(save_failure.inner_, 301);
    AppLifecycleController save_controller(save_failure, links);
    EXPECT_TRUE(save_controller.on_event(
        {AppLifecycleState::ProcessTerminated, 1000, 0, false}, {301}).empty());
    EXPECT_EQ(save_controller.last_error(), "checkpoint_save_failed");

    FailingFlushHostTaskStore flush_failure;
    seed_active(flush_failure.inner_, 302);
    AppLifecycleController flush_controller(flush_failure, links);
    EXPECT_TRUE(flush_controller.on_event(
        {AppLifecycleState::ProcessTerminated, 1000, 0, false}, {302}).empty());
    EXPECT_EQ(flush_controller.last_error(), "durable_flush_failed");

    FailingLoadHostTaskStore load_failure;
    AppLifecycleController load_controller(load_failure, links);
    EXPECT_TRUE(load_controller.rebind_after_restart({}).empty());
    EXPECT_EQ(load_controller.last_error(), "load_failed");
}

} // namespace
} // namespace falcon
