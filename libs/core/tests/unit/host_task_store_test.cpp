/**
 * @file host_task_store_test.cpp
 * @brief MOB-005 memory backend and recovery classification tests
 */

#include <falcon/host_task_store.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <string>
#include <vector>

namespace falcon {
namespace {

HostTaskRecord make_record(TaskId id, TaskStatus status, bool run_requested,
                           bool user_paused = false, int schema = 2,
                           std::uint64_t bytes = 0) {
    HostTaskRecord record;
    record.checkpoint.task_id = id;
    record.checkpoint.url = "https://example.invalid/file.bin";
    record.checkpoint.output_path = "C:/downloads/file.bin";
    record.checkpoint.status = status;
    record.checkpoint.downloaded_bytes = bytes;
    record.checkpoint.total_bytes = 4096;
    record.run_requested = run_requested;
    record.user_paused = user_paused;
    record.generation = (schema == 2) ? 3 : 0;
    record.revision = (schema == 2) ? 2 : 0;
    record.schema_version = schema;
    return record;
}

TEST(HostTaskStoreTest, ActiveRunRequestedResumesWithCheckpointBytes) {
    MemoryHostTaskStore store;
    std::string error;
    ASSERT_TRUE(store.save(make_record(1, TaskStatus::Downloading, true, false, 2, 1234), error));
    const auto outcome = HostTaskRecovery::recover(store, true, true);
    EXPECT_TRUE(outcome.ready);
    EXPECT_TRUE(outcome.quiesced);
    EXPECT_TRUE(outcome.error.empty());
    ASSERT_EQ(outcome.decisions.size(), 1u);
    EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::Start);
    EXPECT_EQ(outcome.decisions[0].reason_code, "active_intent_resume");
    std::vector<HostTaskRecord> loaded;
    ASSERT_TRUE(store.load(loaded, error));
    ASSERT_EQ(loaded.size(), 1u);
    EXPECT_EQ(loaded[0].checkpoint.downloaded_bytes, 1234u);
    EXPECT_EQ(loaded[0].checkpoint.status, TaskStatus::Downloading);
}

TEST(HostTaskStoreTest, PausedIntentAndTerminalStatesNeverRestart) {
    MemoryHostTaskStore store;
    std::string error;
    ASSERT_TRUE(store.save(make_record(2, TaskStatus::Paused, false, true), error));
    ASSERT_TRUE(store.save(make_record(3, TaskStatus::Completed, true), error));
    ASSERT_TRUE(store.save(make_record(4, TaskStatus::Failed, true), error));
    ASSERT_TRUE(store.save(make_record(5, TaskStatus::Cancelled, true), error));
    const auto outcome = HostTaskRecovery::recover(store, true, true);
    ASSERT_EQ(outcome.decisions.size(), 4u);
    EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::ResumePaused);
    EXPECT_EQ(outcome.decisions[0].reason_code, "paused_intent_preserved");
    for (std::size_t i = 1; i < outcome.decisions.size(); ++i) {
        EXPECT_EQ(outcome.decisions[i].action, HostRecoveryAction::RestoreTerminal);
        EXPECT_EQ(outcome.decisions[i].reason_code, "terminal_not_restarted");
    }
    const auto second = HostTaskRecovery::recover(store, true, true);
    EXPECT_EQ(second.decisions.size(), 4u);
    for (const auto& decision : second.decisions) {
        EXPECT_NE(decision.action, HostRecoveryAction::Start);
    }
}

TEST(HostTaskStoreTest, LegacyV1RecordMigratesWithoutLosingBytesOrPauseIntent) {
    MemoryHostTaskStore store;
    std::string error;
    ASSERT_TRUE(store.save(make_record(6, TaskStatus::Paused, false, false, 1, 77), error));
    const auto outcome = HostTaskRecovery::recover(store, true, true);
    ASSERT_EQ(outcome.decisions.size(), 1u);
    EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::ResumePaused);
    EXPECT_EQ(outcome.decisions[0].reason_code, "legacy_paused_intent_preserved");
    std::vector<HostTaskRecord> loaded;
    ASSERT_TRUE(store.load(loaded, error));
    ASSERT_EQ(loaded.size(), 1u);
    EXPECT_EQ(loaded[0].schema_version, kHostTaskSchemaVersion);
    EXPECT_GE(loaded[0].generation, 1u);
    EXPECT_GE(loaded[0].revision, 1u);
    EXPECT_TRUE(loaded[0].user_paused);
    EXPECT_EQ(loaded[0].checkpoint.downloaded_bytes, 77u);
}

TEST(HostTaskStoreTest, ActiveWithoutRunIntentDegradesToPaused) {
    MemoryHostTaskStore store;
    std::string error;
    ASSERT_TRUE(store.save(make_record(7, TaskStatus::Downloading, false), error));
    const auto outcome = HostTaskRecovery::recover(store, true, true);
    ASSERT_EQ(outcome.decisions.size(), 1u);
    EXPECT_EQ(outcome.decisions[0].action, HostRecoveryAction::ResumePaused);
    EXPECT_EQ(outcome.decisions[0].reason_code, "no_run_requested");
    std::vector<HostTaskRecord> loaded;
    ASSERT_TRUE(store.load(loaded, error));
    ASSERT_EQ(loaded.size(), 1u);
    EXPECT_EQ(loaded[0].checkpoint.status, TaskStatus::Paused);
    EXPECT_TRUE(loaded[0].user_paused);
    const auto second = HostTaskRecovery::recover(store, true, true);
    EXPECT_EQ(second.decisions[0].reason_code, "paused_intent_preserved");
    EXPECT_NE(second.decisions[0].action, HostRecoveryAction::Start);
}

TEST(HostTaskStoreTest, RecoveryWaitsForListenersDependenciesAndDrain) {
    MemoryHostTaskStore store;
    std::string error;
    ASSERT_TRUE(store.save(make_record(8, TaskStatus::Downloading, true), error));
    EXPECT_EQ(HostTaskRecovery::recover(store, false, true).error,
              "recovery_not_ready");
    EXPECT_EQ(HostTaskRecovery::recover(store, true, false).error,
              "recovery_not_ready");

    std::atomic<int> pending{2};
    const auto timeout = HostTaskRecovery::recover(
        store, true, true, [&pending]() { return static_cast<std::size_t>(pending.load()); }, 0);
    EXPECT_TRUE(timeout.ready);
    EXPECT_FALSE(timeout.quiesced);
    EXPECT_EQ(timeout.unfinished_operations, 2u);
    EXPECT_EQ(timeout.error, "quiescence_timeout");
    EXPECT_TRUE(timeout.decisions.empty());

    const auto drained = HostTaskRecovery::recover(
        store, true, true,
        [&pending]() {
            const int left = pending.load();
            if (left > 0) pending.store(left - 1);
            return static_cast<std::size_t>(pending.load());
        },
        1000);
    EXPECT_TRUE(drained.quiesced);
    EXPECT_EQ(drained.unfinished_operations, 0u);
    ASSERT_EQ(drained.decisions.size(), 1u);
    EXPECT_EQ(drained.decisions[0].action, HostRecoveryAction::Start);
}

TEST(HostTaskStoreTest, MonotonicCheckpointOrderRejectsStaleSave) {
    MemoryHostTaskStore store;
    std::string error;
    auto fresh = make_record(9, TaskStatus::Downloading, true);
    fresh.generation = 2;
    fresh.revision = 5;
    ASSERT_TRUE(store.save(fresh, error));
    auto stale = fresh;
    stale.generation = 1;
    stale.revision = 9;
    EXPECT_FALSE(store.save(stale, error));
    EXPECT_EQ(error, "stale_checkpoint");
    auto newer = fresh;
    newer.revision = 6;
    newer.checkpoint.downloaded_bytes = 512;
    EXPECT_TRUE(store.save(newer, error));
    std::vector<HostTaskRecord> loaded;
    ASSERT_TRUE(store.load(loaded, error));
    ASSERT_EQ(loaded.size(), 1u);
    EXPECT_EQ(loaded[0].checkpoint.downloaded_bytes, 512u);
}

TEST(HostTaskStoreTest, EraseAndFlushDurableAreClean) {
    MemoryHostTaskStore store;
    std::string error;
    ASSERT_TRUE(store.save(make_record(10, TaskStatus::Pending, false), error));
    EXPECT_EQ(store.size(), 1u);
    EXPECT_TRUE(store.flush_durable(error));
    EXPECT_TRUE(store.erase(10, error));
    EXPECT_EQ(store.size(), 0u);
    EXPECT_STREQ(store.backend_name(), "memory");
}

class FailingStore final : public IHostTaskStore {
public:
    explicit FailingStore(bool fail_flush) : fail_flush_(fail_flush) {}
    [[nodiscard]] const char* backend_name() const noexcept override {
        return "failing-store";
    }
    bool load(std::vector<HostTaskRecord>& out, std::string& error) override {
        return inner_.load(out, error);
    }
    bool save(const HostTaskRecord& record, std::string& error) override {
        if (fail_save_) {
            error = "save_failed";
            return false;
        }
        return inner_.save(record, error);
    }
    bool erase(TaskId task_id, std::string& error) override {
        return inner_.erase(task_id, error);
    }
    bool flush_durable(std::string& error) override {
        if (fail_flush_) {
            error = "flush_failed";
            return false;
        }
        return inner_.flush_durable(error);
    }
    bool fail_save_ = false;
    bool fail_flush_;
    MemoryHostTaskStore inner_;
};

TEST(HostTaskStoreTest, RecoveryActionNamesAndReadinessGuards) {
    EXPECT_STREQ(host_recovery_action_name(HostRecoveryAction::Skip), "skip");
    EXPECT_STREQ(host_recovery_action_name(HostRecoveryAction::Start), "start");
    EXPECT_STREQ(host_recovery_action_name(HostRecoveryAction::ResumePaused),
                 "resume_paused");
    EXPECT_STREQ(host_recovery_action_name(HostRecoveryAction::RestoreTerminal),
                 "restore_terminal");
    EXPECT_STREQ(host_recovery_action_name(HostRecoveryAction::MigratedTerminal),
                 "migrated_terminal");
    EXPECT_STREQ(host_recovery_action_name(static_cast<HostRecoveryAction>(99)),
                 "unknown");

    const auto record = make_record(900, TaskStatus::Downloading, true);
    EXPECT_EQ(classify_host_recovery(record, false, true).reason_code,
              "listeners_not_registered");
    EXPECT_EQ(classify_host_recovery(record, true, false).reason_code,
              "dependencies_not_ready");
}

TEST(HostTaskStoreTest, RecoverySurfacesSaveAndFlushFailures) {
    FailingStore save_failure(false);
    save_failure.fail_save_ = true;
    std::string error;
    ASSERT_TRUE(save_failure.inner_.save(
        make_record(901, TaskStatus::Downloading, false, false, 1), error)) << error;
    const auto save_outcome = HostTaskRecovery::recover(save_failure, true, true);
    EXPECT_EQ(save_outcome.error, "save_failed");

    FailingStore flush_failure(true);
    const auto flush_outcome = HostTaskRecovery::recover(flush_failure, true, true);
    EXPECT_EQ(flush_outcome.error, "flush_failed");
}

} // namespace
} // namespace falcon
