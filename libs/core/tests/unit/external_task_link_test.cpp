/**
 * @file external_task_link_test.cpp
 * @brief MOB-003 durable external-task association and restart reconciliation
 */

#include <falcon/external_task_link.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>

namespace falcon {
namespace {

struct TempJournal {
    std::filesystem::path path;
    explicit TempJournal(const std::string& name)
        : path(std::filesystem::temp_directory_path() /
               (name + "-" +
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

TEST(ExternalTaskLinkTest, PendingBindSurvivesRestartBeforeIdWriteback) {
    TempJournal tmp("mob003-pending");
    {
        ExternalTaskLinkStore store(tmp.path);
        ASSERT_TRUE(store.record_pending_bind(
            101, ExecutionBackendKind::SystemTransferAgent,
            SystemAgentMode::SystemOwned, "local-session-1", 3,
            ExternalLinkUserIntent::Run));
    }
    ExternalTaskLinkStore recovered(tmp.path);
    ExternalTaskLink link;
    ASSERT_TRUE(recovered.get(101, link));
    EXPECT_EQ(link.state, ExternalLinkState::PendingBind);
    EXPECT_EQ(link.backend_session_id, "local-session-1");
    EXPECT_EQ(link.generation, 3u);
    EXPECT_EQ(link.user_intent, ExternalLinkUserIntent::Run);
    EXPECT_EQ(recovered.torn_tail_bytes(), 0u);

    const auto decisions = recovered.reconcile([](const ExternalTaskLink& probe) {
        EXPECT_EQ(probe.backend_session_id, "local-session-1");
        return ExternalTaskObservation{true, false, 128};
    });
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(decisions[0].action,
              ReconcileDecision::Action::RebindPending);
    EXPECT_EQ(decisions[0].reason_code, "pending_external_id_recovered");
    EXPECT_TRUE(recovered.bind_external_id(101, "os-task-9", 3));
    ASSERT_TRUE(recovered.get(101, link));
    EXPECT_EQ(link.state, ExternalLinkState::Bound);
    EXPECT_EQ(link.external_task_id, "os-task-9");
}

TEST(ExternalTaskLinkTest, ExternalCompletionBeforeWritebackIsAdoptedOnce) {
    TempJournal tmp("mob003-early-complete");
    {
        ExternalTaskLinkStore store(tmp.path);
        ASSERT_TRUE(store.record_pending_bind(
            102, ExecutionBackendKind::SystemTransferAgent,
            SystemAgentMode::SystemOwned, "local-session-2", 5,
            ExternalLinkUserIntent::Run));
    }
    ExternalTaskLinkStore recovered(tmp.path);
    int probes = 0;
    const auto decisions = recovered.reconcile(
        [&probes](const ExternalTaskLink&) {
            ++probes;
            return ExternalTaskObservation{true, true, 4096};
        });
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(decisions[0].action,
              ReconcileDecision::Action::AdoptExternalCompletion);
    EXPECT_EQ(probes, 1);
    ExternalTaskLink link;
    ASSERT_TRUE(recovered.get(102, link));
    EXPECT_EQ(link.state, ExternalLinkState::Completed);
    EXPECT_EQ(link.observed_bytes, 4096u);

    const auto second = recovered.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 4096};
    });
    EXPECT_EQ(second[0].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(second[0].reason_code, "external_completed");
    EXPECT_FALSE(recovered.observe_external_completion(102, "os-task-x", 5, 4096));
    EXPECT_EQ(recovered.last_error(), "duplicate_callback");
}

TEST(ExternalTaskLinkTest, PausedUserIntentSurvivesRestartAndBlocksAutoStart) {
    TempJournal tmp("mob003-paused");
    {
        ExternalTaskLinkStore store(tmp.path);
        ASSERT_TRUE(store.record_pending_bind(
            103, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
            "native-3", 2, ExternalLinkUserIntent::Run));
        ASSERT_TRUE(store.update_user_intent(103, ExternalLinkUserIntent::Paused, 2));
    }
    ExternalTaskLinkStore recovered(tmp.path);
    ExternalTaskLink link;
    ASSERT_TRUE(recovered.get(103, link));
    EXPECT_EQ(link.user_intent, ExternalLinkUserIntent::Paused);
    EXPECT_EQ(link.state, ExternalLinkState::PendingBind);
    const auto decisions = recovered.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, false, 64};
    });
    EXPECT_EQ(decisions[0].action, ReconcileDecision::Action::RebindPending);
    ASSERT_TRUE(recovered.get(103, link));
    EXPECT_EQ(link.user_intent, ExternalLinkUserIntent::Paused);
}

TEST(ExternalTaskLinkTest, CancelledIntentRejectsLateBindAndCompletion) {
    TempJournal tmp("mob003-cancelled");
    {
        ExternalTaskLinkStore store(tmp.path);
        ASSERT_TRUE(store.record_pending_bind(
            104, ExecutionBackendKind::RemoteDaemon, SystemAgentMode::None,
            "daemon-4", 6, ExternalLinkUserIntent::Run));
        ASSERT_TRUE(store.update_user_intent(104, ExternalLinkUserIntent::Cancelled, 6));
    }
    ExternalTaskLinkStore recovered(tmp.path);
    EXPECT_FALSE(recovered.bind_external_id(104, "daemon-task-4", 6));
    EXPECT_EQ(recovered.last_error(), "newer_state_preserved");
    EXPECT_FALSE(recovered.observe_external_completion(104, "daemon-task-4", 6, 100));
    EXPECT_EQ(recovered.last_error(), "cancelled_by_user");
    int probes = 0;
    const auto decisions = recovered.reconcile([&probes](const ExternalTaskLink&) {
        ++probes;
        return ExternalTaskObservation{true, true, 100};
    });
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(probes, 0);
    EXPECT_EQ(decisions[0].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(decisions[0].reason_code, "user_cancelled");
    ExternalTaskLink link;
    ASSERT_TRUE(recovered.get(104, link));
    EXPECT_EQ(link.state, ExternalLinkState::Cancelled);
}

TEST(ExternalTaskLinkTest, ExternalDisappearanceMarksOrphanedWithoutDuplicateDownload) {
    TempJournal tmp("mob003-disappeared");
    {
        ExternalTaskLinkStore store(tmp.path);
        ASSERT_TRUE(store.record_pending_bind(
            105, ExecutionBackendKind::SystemTransferAgent,
            SystemAgentMode::SystemOwned, "local-5", 1,
            ExternalLinkUserIntent::Run));
        ASSERT_TRUE(store.bind_external_id(105, "os-task-5", 1));
    }
    ExternalTaskLinkStore recovered(tmp.path);
    const auto decisions = recovered.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{false, false, 0};
    });
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(decisions[0].action, ReconcileDecision::Action::ClearStale);
    EXPECT_EQ(decisions[0].reason_code, "external_task_disappeared");
    ExternalTaskLink link;
    ASSERT_TRUE(recovered.get(105, link));
    EXPECT_EQ(link.state, ExternalLinkState::Orphaned);
    const auto second = recovered.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 999};
    });
    EXPECT_EQ(second[0].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(second[0].reason_code, "already_orphaned");
    ASSERT_TRUE(recovered.get(105, link));
    EXPECT_EQ(link.state, ExternalLinkState::Orphaned);
}

TEST(ExternalTaskLinkTest, StaleAndMismatchedCallbacksAreIgnored) {
    TempJournal tmp("mob003-stale");
    ExternalTaskLinkStore store(tmp.path);
    ASSERT_TRUE(store.record_pending_bind(
        106, ExecutionBackendKind::RemoteDaemon, SystemAgentMode::None,
        "daemon-6", 9, ExternalLinkUserIntent::Run));
    ASSERT_TRUE(store.bind_external_id(106, "remote-6", 9));
    EXPECT_FALSE(store.bind_external_id(106, "remote-older", 8));
    EXPECT_EQ(store.last_error(), "stale_generation");
    EXPECT_FALSE(store.observe_external_completion(106, "remote-other", 9, 10));
    EXPECT_EQ(store.last_error(), "external_id_mismatch");
    EXPECT_FALSE(store.observe_external_completion(106, "remote-6", 10, 10));
    EXPECT_EQ(store.last_error(), "generation_mismatch");
    EXPECT_FALSE(store.update_user_intent(106, ExternalLinkUserIntent::Paused, 8));
    EXPECT_EQ(store.last_error(), "stale_generation");
    ExternalTaskLink link;
    ASSERT_TRUE(store.get(106, link));
    EXPECT_EQ(link.state, ExternalLinkState::Bound);
    EXPECT_EQ(link.external_task_id, "remote-6");
    EXPECT_EQ(link.generation, 9u);
}

TEST(ExternalTaskLinkTest, TornJournalTailIsTruncatedAndHealthyRecordsSurvive) {
    TempJournal tmp("mob003-torn");
    {
        ExternalTaskLinkStore store(tmp.path);
        ASSERT_TRUE(store.record_pending_bind(
            107, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
            "native-7", 4, ExternalLinkUserIntent::Run));
        ASSERT_TRUE(store.bind_external_id(107, "external-7", 4));
    }
    {
        std::ofstream out(tmp.path, std::ios::binary | std::ios::app);
        out << "V1|deadbeef|broken|tail-without-checksum\nV1|partial";
    }
    ExternalTaskLinkStore recovered(tmp.path);
    EXPECT_GT(recovered.torn_tail_bytes(), 0u);
    EXPECT_EQ(recovered.last_error(), "torn_journal_tail_truncated");
    ExternalTaskLink link;
    ASSERT_TRUE(recovered.get(107, link));
    EXPECT_EQ(link.state, ExternalLinkState::Bound);
    EXPECT_EQ(link.external_task_id, "external-7");
    ASSERT_TRUE(recovered.observe_external_completion(107, "external-7", 4, 2048));
    ExternalTaskLinkStore reopened(tmp.path);
    EXPECT_EQ(reopened.torn_tail_bytes(), 0u);
    ASSERT_TRUE(reopened.get(107, link));
    EXPECT_EQ(link.state, ExternalLinkState::Completed);
    EXPECT_EQ(link.observed_bytes, 2048u);
}

} // namespace
} // namespace falcon
