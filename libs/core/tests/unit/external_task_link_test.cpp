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
#include <iomanip>
#include <sstream>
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

TEST(ExternalTaskLinkTest, EnumNamesAndRejectedTransitionsAreReported) {
    EXPECT_STREQ(external_link_state_name(ExternalLinkState::PendingBind), "pending_bind");
    EXPECT_STREQ(external_link_state_name(ExternalLinkState::Bound), "bound");
    EXPECT_STREQ(external_link_state_name(ExternalLinkState::Completed), "completed");
    EXPECT_STREQ(external_link_state_name(ExternalLinkState::Cancelled), "cancelled");
    EXPECT_STREQ(external_link_state_name(ExternalLinkState::Orphaned), "orphaned");
    EXPECT_STREQ(external_link_state_name(static_cast<ExternalLinkState>(255)), "unknown");

    EXPECT_STREQ(external_link_intent_name(ExternalLinkUserIntent::Run), "run");
    EXPECT_STREQ(external_link_intent_name(ExternalLinkUserIntent::Paused), "paused");
    EXPECT_STREQ(external_link_intent_name(ExternalLinkUserIntent::Cancelled), "cancelled");
    EXPECT_STREQ(external_link_intent_name(static_cast<ExternalLinkUserIntent>(255)), "unknown");

    TempJournal tmp("mob003-invalid");
    ExternalTaskLinkStore store(tmp.path);
    EXPECT_FALSE(store.has(201));
    EXPECT_FALSE(store.record_pending_bind(
        INVALID_TASK_ID, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "native-201", 1, ExternalLinkUserIntent::Run));
    EXPECT_EQ(store.last_error(), "invalid_pending_bind");
    EXPECT_FALSE(store.record_pending_bind(
        201, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "", 1, ExternalLinkUserIntent::Run));
    EXPECT_EQ(store.last_error(), "invalid_pending_bind");
    EXPECT_FALSE(store.bind_external_id(201, "", 1));
    EXPECT_EQ(store.last_error(), "invalid_external_id");
    EXPECT_FALSE(store.bind_external_id(201, "ext-201", 1));
    EXPECT_EQ(store.last_error(), "unknown_task");
    EXPECT_FALSE(store.update_user_intent(201, ExternalLinkUserIntent::Paused, 1));
    EXPECT_EQ(store.last_error(), "unknown_task");
    EXPECT_FALSE(store.observe_external_completion(201, "ext-201", 1, 64));
    EXPECT_EQ(store.last_error(), "unknown_task");
    EXPECT_TRUE(store.all().empty());

    ASSERT_TRUE(store.record_pending_bind(
        201, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "native-201", 4, ExternalLinkUserIntent::Run));
    EXPECT_TRUE(store.has(201));
    EXPECT_EQ(store.all().size(), 1u);
    EXPECT_FALSE(store.record_pending_bind(
        201, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "native-201", 3, ExternalLinkUserIntent::Run));
    EXPECT_EQ(store.last_error(), "stale_generation");
    EXPECT_FALSE(store.bind_external_id(201, "ext-201", 3));
    EXPECT_EQ(store.last_error(), "stale_generation");
    EXPECT_FALSE(store.update_user_intent(201, ExternalLinkUserIntent::Paused, 3));
    EXPECT_EQ(store.last_error(), "stale_generation");
    ASSERT_TRUE(store.bind_external_id(201, "ext-201", 4));
    EXPECT_FALSE(store.observe_external_completion(201, "ext-201", 3, 64));
    EXPECT_EQ(store.last_error(), "generation_mismatch");

    const auto no_probe = store.reconcile({});
    ASSERT_EQ(no_probe.size(), 1u);
    EXPECT_EQ(no_probe[0].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(no_probe[0].reason_code, "no_probe");

    ASSERT_TRUE(store.update_user_intent(201, ExternalLinkUserIntent::Cancelled, 4));
    EXPECT_FALSE(store.update_user_intent(201, ExternalLinkUserIntent::Run, 4));
    EXPECT_EQ(store.last_error(), "terminal_state_preserved");
    EXPECT_FALSE(store.record_pending_bind(
        201, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "native-201", 5, ExternalLinkUserIntent::Run));
    EXPECT_EQ(store.last_error(), "terminal_link_preserved");
    EXPECT_FALSE(store.bind_external_id(201, "ext-201", 5));
    EXPECT_EQ(store.last_error(), "newer_state_preserved");
    EXPECT_FALSE(store.observe_external_completion(201, "", 4, 64));
    EXPECT_EQ(store.last_error(), "cancelled_by_user");

    const auto missing = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{false, false, 0};
    });
    ASSERT_EQ(missing.size(), 1u);
    EXPECT_EQ(missing[0].reason_code, "user_cancelled");
}

TEST(ExternalTaskLinkTest, ReconcilePendingMissingAndBoundCompletedWithCancelledIntent) {
    TempJournal tmp("mob003-reconcile-edges");
    ExternalTaskLinkStore store(tmp.path);
    ASSERT_TRUE(store.record_pending_bind(
        202, ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned,
        "agent-202", 2, ExternalLinkUserIntent::Run));
    const auto cleared = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{false, false, 0};
    });
    ASSERT_EQ(cleared.size(), 1u);
    EXPECT_EQ(cleared[0].action, ReconcileDecision::Action::ClearStale);
    EXPECT_EQ(cleared[0].reason_code, "external_task_missing_before_bind");
    ExternalTaskLink link;
    ASSERT_TRUE(store.get(202, link));
    EXPECT_EQ(link.state, ExternalLinkState::Orphaned);

    ASSERT_TRUE(store.record_pending_bind(
        203, ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned,
        "agent-203", 2, ExternalLinkUserIntent::Run));
    const auto completed = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 4096};
    });
    ASSERT_EQ(completed.size(), 2u);
    EXPECT_EQ(completed[0].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(completed[0].reason_code, "already_orphaned");
    EXPECT_EQ(completed[1].action, ReconcileDecision::Action::AdoptExternalCompletion);
    EXPECT_EQ(completed[1].reason_code, "external_completed_before_bind_writeback");

    ASSERT_TRUE(store.record_pending_bind(
        204, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "native-204", 1, ExternalLinkUserIntent::Run));
    ASSERT_TRUE(store.bind_external_id(204, "ext-204", 1));
    ASSERT_TRUE(store.update_user_intent(204, ExternalLinkUserIntent::Cancelled, 1));
    const auto ignored = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 128};
    });
    ASSERT_EQ(ignored.size(), 3u);
    EXPECT_EQ(ignored[0].reason_code, "already_orphaned");
    EXPECT_EQ(ignored[1].reason_code, "external_completed");
    EXPECT_EQ(ignored[2].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(ignored[2].reason_code, "user_cancelled");
}

TEST(ExternalTaskLinkTest, JournalOpenFailureAndUppercaseChecksumDecode) {
    TempJournal tmp("mob003-journal-err");
    const std::filesystem::path missing_dir =
        tmp.path.parent_path() / ("mob003-missing-dir-" + tmp.path.filename().string());
    ExternalTaskLinkStore store(missing_dir / "links.journal");
    EXPECT_FALSE(store.record_pending_bind(
        205, ExecutionBackendKind::NativeEngine, SystemAgentMode::None,
        "native-205", 1, ExternalLinkUserIntent::Run));
    EXPECT_EQ(store.last_error(), "journal_open_failed");

    // A valid journal line with an uppercase FNV checksum must decode cleanly.
    const std::string body = "V1|00000000000000cd|0|0|6e61746976652d323035||0000000000000001|0|0|0000000000000001|0000000000000000";
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : body) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    std::ostringstream upper;
    upper << std::uppercase << std::hex << std::setw(16) << std::setfill('0') << hash;
    std::ofstream out(tmp.path, std::ios::binary);
    out << body << "|" << upper.str() << "\n";
    out.close();
    ExternalTaskLinkStore recovered(tmp.path);
    EXPECT_TRUE(recovered.has(205));
    EXPECT_EQ(recovered.torn_tail_bytes(), 0u);
}

TEST(ExternalTaskLinkTest, BoundExternalCompletionAndCancelledIntentAreReconciled) {
    TempJournal tmp("mob003-bound-completion");
    ExternalTaskLinkStore store(tmp.path);
    ASSERT_TRUE(store.record_pending_bind(
        302, ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned,
        "agent-302", 2, ExternalLinkUserIntent::Run));
    ASSERT_TRUE(store.bind_external_id(302, "ext-302", 2));
    const auto completed = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 2048};
    });
    ASSERT_EQ(completed.size(), 1u);
    EXPECT_EQ(completed[0].action, ReconcileDecision::Action::AdoptExternalCompletion);
    EXPECT_EQ(completed[0].reason_code, "external_completed");
    ExternalTaskLink link;
    ASSERT_TRUE(store.get(302, link));
    EXPECT_EQ(link.state, ExternalLinkState::Completed);

    ASSERT_TRUE(store.record_pending_bind(
        303, ExecutionBackendKind::SystemTransferAgent, SystemAgentMode::SystemOwned,
        "agent-303", 2, ExternalLinkUserIntent::Run));
    ASSERT_TRUE(store.bind_external_id(303, "ext-303", 2));
    ASSERT_TRUE(store.update_user_intent(303, ExternalLinkUserIntent::Cancelled, 2));
    const auto ignored = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 128};
    });
    ASSERT_EQ(ignored.size(), 2u);
    EXPECT_EQ(ignored[1].action, ReconcileDecision::Action::Keep);
    EXPECT_EQ(ignored[1].reason_code, "user_cancelled");
}

TEST(ExternalTaskLinkTest, UppercaseHexFieldsAndMalformedJournalLines) {
    auto checksummed = [](const std::string& body) {
        std::uint64_t hash = 14695981039346656037ULL;
        for (unsigned char c : body) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        std::ostringstream out;
        out << std::uppercase << std::hex << std::setw(16) << std::setfill('0')
            << hash;
        return body + "|" + out.str() + "\n";
    };
    const std::string prefix = "V1|";
    const std::string suffix = "|0000000000000001|0|0|0000000000000001|0000000000000000";

    TempJournal upper_tmp("mob003-upper-fields");
    {
        std::ofstream out(upper_tmp.path, std::ios::binary);
        out << checksummed(prefix +
                           "00000000000000CD|0|0|6E61746976652D323035|" +
                           suffix);
    }
    ExternalTaskLinkStore upper(upper_tmp.path);
    EXPECT_TRUE(upper.has(205));
    EXPECT_EQ(upper.torn_tail_bytes(), 0u);
    ExternalTaskLink link;
    ASSERT_TRUE(upper.get(205, link));
    EXPECT_EQ(link.backend_session_id, "native-205");

    const std::vector<std::string> bad_bodies = {
        prefix + "ZZZZ|0|0|6e61746976652d323035|" + suffix,
        prefix + "0000000000000001|0|0|ZZZZ|" + suffix,
        prefix + "0000000000000001|notanumber|0|6e61746976652d323035|" + suffix,
        prefix + "0000000000000001|99|0|6e61746976652d323035|" + suffix,
    };
    for (const auto& body : bad_bodies) {
        TempJournal bad_tmp("mob003-bad-line");
        {
            std::ofstream out(bad_tmp.path, std::ios::binary);
            out << checksummed(body);
        }
        ExternalTaskLinkStore store(bad_tmp.path);
        EXPECT_TRUE(store.all().empty()) << body;
        EXPECT_GT(store.torn_tail_bytes(), 0u) << body;
    }
}

TEST(ExternalTaskLinkTest, ReconcileBoundLinkWithCancelledIntentIgnoresCompletion) {
    TempJournal tmp("mob003-bound-cancelled-completion");
    auto checksummed = [](const std::string& body) {
        std::uint64_t hash = 14695981039346656037ULL;
        for (unsigned char c : body) {
            hash ^= c;
            hash *= 1099511628211ULL;
        }
        std::ostringstream out;
        out << std::uppercase << std::hex << std::setw(16) << std::setfill('0')
            << hash;
        return body + "|" + out.str() + "\n";
    };
    // Bound state with Cancelled user intent can only arrive from a replayed
    // journal record written before the cancellation state transition.
    const std::string body =
        "V1|0000000000000131|1|2|6167656E74|657874|"
        "0000000000000002|2|1|0000000000000002|0000000000000000";
    {
        std::ofstream out(tmp.path, std::ios::binary);
        out << checksummed(body);
    }
    ExternalTaskLinkStore store(tmp.path);
    ASSERT_EQ(store.torn_tail_bytes(), 0u);
    ASSERT_TRUE(store.has(305));
    const auto decisions = store.reconcile([](const ExternalTaskLink&) {
        return ExternalTaskObservation{true, true, 128};
    });
    ASSERT_EQ(decisions.size(), 1u);
    EXPECT_EQ(decisions[0].action, ReconcileDecision::Action::PreserveNewState);
    EXPECT_EQ(decisions[0].reason_code, "cancelled_ignores_completion");
}

#if defined(__linux__)
TEST(ExternalTaskLinkTest, JournalWriteFailureIsReported) {
    ExternalTaskLinkStore store(std::filesystem::path("/dev/full"));
    EXPECT_FALSE(store.record_pending_bind(
        306, ExecutionBackendKind::SystemTransferAgent,
        SystemAgentMode::SystemOwned, "full-session", 3,
        ExternalLinkUserIntent::Run));
    EXPECT_EQ(store.last_error(), "journal_write_failed");
}
#endif

} // namespace
} // namespace falcon
