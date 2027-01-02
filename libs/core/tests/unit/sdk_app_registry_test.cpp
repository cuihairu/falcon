/**
 * @file sdk_app_registry_test.cpp
 * @brief SDK-013 application registration, disable and ownership audit tests
 */

#include <falcon/sdk_app_registry.hpp>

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
               ("sdk013-" + name + "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()) + ".audit")) {}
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

SdkAppRecord make_app(const std::string& id, const std::string& org) {
    SdkAppRecord record;
    record.app_id = id;
    record.organization_id = org;
    record.display_name = "Test App";
    return record;
}

TEST(SdkAppRegistryTest, RegistrationProducesTraceableAuditEvent) {
    SdkAppRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_app(make_app("app-1", "org-a"), "admin@org-a",
                                      1000, error)) << error;
    SdkAppRecord record;
    ASSERT_TRUE(registry.get("app-1", record));
    EXPECT_EQ(record.organization_id, "org-a");
    EXPECT_EQ(record.status, SdkAppStatus::Active);
    EXPECT_EQ(record.revision, 1u);
    EXPECT_TRUE(registry.active_in_organization("app-1", "org-a"));
    EXPECT_FALSE(registry.active_in_organization("app-1", "org-b"));

    const auto events = registry.audit_events("app-1");
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].sequence, 1u);
    EXPECT_EQ(events[0].kind, SdkAppEventKind::Registered);
    EXPECT_EQ(events[0].to_organization_id, "org-a");
    EXPECT_EQ(events[0].actor, "admin@org-a");
    EXPECT_EQ(events[0].timestamp_epoch, 1000u);
    EXPECT_STREQ(sdk_app_event_kind_name(events[0].kind), "registered");
}

TEST(SdkAppRegistryTest, DisableAndReenableProduceOrderedEvents) {
    SdkAppRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_app(make_app("app-2", "org-a"), "admin", 100, error));
    ASSERT_TRUE(registry.set_disabled("app-2", true, "ops", 200, "security", error)) << error;
    SdkAppRecord record;
    ASSERT_TRUE(registry.get("app-2", record));
    EXPECT_EQ(record.status, SdkAppStatus::Disabled);
    EXPECT_FALSE(registry.active_in_organization("app-2", "org-a"));
    EXPECT_TRUE(registry.set_disabled("app-2", false, "ops", 300, "restored", error)) << error;
    ASSERT_TRUE(registry.get("app-2", record));
    EXPECT_EQ(record.status, SdkAppStatus::Active);
    EXPECT_EQ(record.revision, 3u);

    const auto events = registry.audit_events("app-2");
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(events[0].kind, SdkAppEventKind::Registered);
    EXPECT_EQ(events[1].kind, SdkAppEventKind::Disabled);
    EXPECT_EQ(events[1].reason, "security");
    EXPECT_EQ(events[1].revision, 2u);
    EXPECT_EQ(events[2].kind, SdkAppEventKind::Reenabled);
    EXPECT_EQ(events[2].reason, "restored");
    EXPECT_EQ(events[2].revision, 3u);
    EXPECT_EQ(events[2].sequence, 3u);
}

TEST(SdkAppRegistryTest, OrganizationChangeRecordsFromToAndUpdatesOwnership) {
    SdkAppRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_app(make_app("app-3", "org-a"), "admin", 10, error));
    ASSERT_TRUE(registry.change_organization("app-3", "org-b", "migration", 20,
                                             "acquisition", error)) << error;
    EXPECT_FALSE(registry.active_in_organization("app-3", "org-a"));
    EXPECT_TRUE(registry.active_in_organization("app-3", "org-b"));
    const auto events = registry.audit_events("app-3");
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[1].kind, SdkAppEventKind::OrganizationChanged);
    EXPECT_EQ(events[1].from_organization_id, "org-a");
    EXPECT_EQ(events[1].to_organization_id, "org-b");
    EXPECT_EQ(events[1].reason, "acquisition");
    EXPECT_EQ(events[1].revision, 2u);
}

TEST(SdkAppRegistryTest, InvalidOperationsNeverMutateOrAudit) {
    SdkAppRegistry registry;
    std::string error;
    EXPECT_FALSE(registry.register_app(make_app("", "org-a"), "admin", 1, error));
    EXPECT_EQ(error, "invalid_app_identity");
    EXPECT_FALSE(registry.register_app(make_app("app-4", ""), "admin", 1, error));
    EXPECT_FALSE(registry.register_app(make_app("app-4", "org-a"), "", 1, error));
    EXPECT_EQ(error, "missing_actor");
    ASSERT_TRUE(registry.register_app(make_app("app-4", "org-a"), "admin", 1, error));
    EXPECT_FALSE(registry.register_app(make_app("app-4", "org-b"), "admin", 2, error));
    EXPECT_EQ(error, "duplicate_app_id");
    EXPECT_FALSE(registry.set_disabled("missing", true, "ops", 2, "", error));
    EXPECT_FALSE(registry.set_disabled("app-4", false, "ops", 2, "", error));
    EXPECT_EQ(error, "no_state_change");
    EXPECT_FALSE(registry.change_organization("app-4", "org-a", "ops", 2, "", error));
    EXPECT_EQ(error, "no_state_change");
    ASSERT_TRUE(registry.set_disabled("app-4", true, "ops", 3, "", error));
    EXPECT_FALSE(registry.change_organization("app-4", "org-b", "ops", 4, "", error));
    EXPECT_EQ(error, "app_disabled");
    EXPECT_EQ(registry.audit_events().size(), 2u);
}

TEST(SdkAppRegistryTest, AuditJournalSurvivesReopen) {
    TempJournal journal("reopen");
    std::string error;
    {
        SdkAppRegistry registry(journal.path);
        ASSERT_TRUE(registry.register_app(make_app("app-5", "org-a"), "admin", 100, error));
        ASSERT_TRUE(registry.change_organization("app-5", "org-b", "admin", 200,
                                                 "move", error)) << error;
        ASSERT_TRUE(registry.set_disabled("app-5", true, "ops", 300, "freeze", error)) << error;
    }
    SdkAppRegistry reopened(journal.path);
    EXPECT_EQ(reopened.torn_tail_bytes(), 0u);
    SdkAppRecord record;
    ASSERT_TRUE(reopened.get("app-5", record));
    EXPECT_EQ(record.organization_id, "org-b");
    EXPECT_EQ(record.status, SdkAppStatus::Disabled);
    EXPECT_EQ(record.revision, 3u);
    EXPECT_EQ(reopened.audit_events("app-5").size(), 3u);
    EXPECT_EQ(reopened.audit_events("app-5")[2].reason, "freeze");
}

TEST(SdkAppRegistryTest, TornJournalTailIsTruncatedAndReplayStaysConsistent) {
    TempJournal journal("torn");
    std::string error;
    {
        SdkAppRegistry registry(journal.path);
        ASSERT_TRUE(registry.register_app(make_app("app-6", "org-a"), "admin", 100, error));
        ASSERT_TRUE(registry.change_organization("app-6", "org-b", "admin", 200,
                                                 "move", error)) << error;
    }
    {
        std::ofstream out(journal.path, std::ios::binary | std::ios::app);
        out << "V1|deadbeef|corrupt|tail\nV1|partial";
    }
    SdkAppRegistry recovered(journal.path);
    EXPECT_GT(recovered.torn_tail_bytes(), 0u);
    EXPECT_EQ(recovered.audit_events("app-6").size(), 2u);
    EXPECT_TRUE(recovered.active_in_organization("app-6", "org-b"));
    ASSERT_TRUE(recovered.set_disabled("app-6", true, "ops", 300, "freeze", error)) << error;
    SdkAppRegistry reopened(journal.path);
    EXPECT_EQ(reopened.torn_tail_bytes(), 0u);
    EXPECT_EQ(reopened.audit_events("app-6").size(), 3u);
    EXPECT_EQ(reopened.audit_events("app-6")[2].sequence, 3u);
}

TEST(SdkAppRegistryTest, DisabledRegistrationPreservesStatusAcrossReopen) {
    TempJournal journal("initial-disabled");
    std::string error;
    {
        SdkAppRegistry registry(journal.path);
        SdkAppRecord record = make_app("app-7", "org-a");
        record.status = SdkAppStatus::Disabled;
        ASSERT_TRUE(registry.register_app(record, "admin", 42, error)) << error;
        EXPECT_FALSE(registry.active_in_organization("app-7", "org-a"));
    }
    SdkAppRegistry reopened(journal.path);
    SdkAppRecord record;
    ASSERT_TRUE(reopened.get("app-7", record));
    EXPECT_EQ(record.status, SdkAppStatus::Disabled);
    EXPECT_EQ(record.revision, 1u);
    EXPECT_EQ(record.updated_at_epoch, 42u);
    EXPECT_EQ(reopened.audit_events("app-7").size(), 1u);
    EXPECT_TRUE(reopened.set_disabled("app-7", false, "ops", 43,
                                      "approved", error)) << error;
    EXPECT_TRUE(reopened.active_in_organization("app-7", "org-a"));
}

TEST(SdkAppRegistryTest, CorruptedChecksumRejectsTailAndKeepsPriorEvents) {
    TempJournal journal("checksum");
    std::string error;
    {
        SdkAppRegistry registry(journal.path);
        ASSERT_TRUE(registry.register_app(make_app("app-8", "org-a"), "admin",
                                          100, error)) << error;
    }
    {
        std::ofstream out(journal.path, std::ios::binary | std::ios::app);
        out << "V1|0000000000000002|" << "6170702d38" << "|3|"
            << "6f72672d61" << "|" << "6f72672d62" << "|" << "61646d696e"
            << "|" << "6d6f7665" << "|" << "0000000000000200"
            << "|" << "0000000000000002" << "|0|1234567890abcdef\n";
    }
    SdkAppRegistry recovered(journal.path);
    EXPECT_GT(recovered.torn_tail_bytes(), 0u);
    EXPECT_EQ(recovered.audit_events().size(), 1u);
    EXPECT_TRUE(recovered.active_in_organization("app-8", "org-a"));
    ASSERT_TRUE(recovered.change_organization("app-8", "org-b", "admin", 200,
                                              "move", error)) << error;
    EXPECT_TRUE(recovered.active_in_organization("app-8", "org-b"));
    SdkAppRegistry reopened(journal.path);
    EXPECT_EQ(reopened.torn_tail_bytes(), 0u);
    EXPECT_EQ(reopened.audit_events("app-8").size(), 2u);
}

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string checksummed(const std::string& body) {
    std::ostringstream out;
    out << std::hex << std::uppercase << std::setw(16) << std::setfill('0')
        << fnv1a(body);
    return body + "|" + out.str() + "\n";
}

TEST(SdkAppRegistryTest, EventNamesAndRecordListingCoverEveryKind) {
    EXPECT_STREQ(sdk_app_event_kind_name(SdkAppEventKind::Registered), "registered");
    EXPECT_STREQ(sdk_app_event_kind_name(SdkAppEventKind::Disabled), "disabled");
    EXPECT_STREQ(sdk_app_event_kind_name(SdkAppEventKind::Reenabled), "reenabled");
    EXPECT_STREQ(sdk_app_event_kind_name(SdkAppEventKind::OrganizationChanged),
                 "organization_changed");
    EXPECT_STREQ(sdk_app_event_kind_name(static_cast<SdkAppEventKind>(99)), "unknown");

    SdkAppRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_app(make_app("app-a", "org-a"), "admin", 1, error));
    ASSERT_TRUE(registry.register_app(make_app("app-b", "org-b"), "admin", 2, error));
    const auto apps = registry.apps();
    ASSERT_EQ(apps.size(), 2u);
    EXPECT_EQ(apps[0].app_id, "app-a");
    EXPECT_EQ(apps[1].app_id, "app-b");
}

TEST(SdkAppRegistryTest, MissingActorsAndUnknownOrEmptyOrganizationsAreRejected) {
    SdkAppRegistry registry;
    std::string error;
    ASSERT_TRUE(registry.register_app(make_app("app-x", "org-a"), "admin", 1, error));
    EXPECT_FALSE(registry.set_disabled("missing", true, "ops", 2, "", error));
    EXPECT_EQ(error, "unknown_app");
    EXPECT_FALSE(registry.set_disabled("app-x", true, "", 2, "", error));
    EXPECT_EQ(error, "missing_actor");
    EXPECT_FALSE(registry.change_organization("missing", "org-b", "ops", 2, "", error));
    EXPECT_EQ(error, "unknown_app");
    EXPECT_FALSE(registry.change_organization("app-x", "org-b", "", 2, "", error));
    EXPECT_EQ(error, "missing_actor");
    EXPECT_FALSE(registry.change_organization("app-x", "", "ops", 2, "", error));
    EXPECT_EQ(error, "invalid_organization");
}

TEST(SdkAppRegistryTest, UnopenableJournalReportsAppendFailure) {
    const auto path = std::filesystem::temp_directory_path() /
                      "falcon-missing-sdk013-dir" / "journal.audit";
    SdkAppRegistry registry(path);
    std::string error;
    EXPECT_FALSE(registry.register_app(make_app("app-z", "org-a"), "admin", 1, error));
    EXPECT_EQ(error, "audit_journal_open_failed");
    EXPECT_EQ(registry.audit_events().size(), 0u);
}

TEST(SdkAppRegistryTest, UppercaseHexAndMalformedDecodedFieldsAreHandled) {
    TempJournal journal("uppercase-hex");
    {
        std::ofstream out(journal.path, std::ios::binary | std::ios::trunc);
        // Uppercase hex digits in sequence, ids, timestamps and checksum.
        out << checksummed("V1|0000000000000001|4150502D55|0||"
                           "6F72672D41|61646D696E||0000000000000064|"
                           "0000000000000001|0");
        // Valid FNV checksum but non-numeric kind and status.
        out << checksummed("V1|0000000000000002|4150502D56|notanumber||"
                           "6F72672D41|61646D696E||0000000000000064|"
                           "0000000000000002|notastatus");
    }
    SdkAppRegistry recovered(journal.path);
    EXPECT_EQ(recovered.audit_events().size(), 1u);
    EXPECT_GT(recovered.torn_tail_bytes(), 0u);
    SdkAppRecord record;
    ASSERT_TRUE(recovered.get("APP-U", record));
    EXPECT_EQ(record.organization_id, "org-A");
    EXPECT_EQ(record.updated_at_epoch, 100u);

    TempJournal bad_hex_journal("bad-hex");
    {
        std::ofstream out(bad_hex_journal.path, std::ios::binary | std::ios::trunc);
        out << checksummed("V1|0000000000000001|ZZZZ|0||"
                           "6F72672D41|61646D696E||0000000000000064|"
                           "0000000000000001|0");
    }
    SdkAppRegistry bad_hex(bad_hex_journal.path);
    EXPECT_EQ(bad_hex.audit_events().size(), 0u);
    EXPECT_GT(bad_hex.torn_tail_bytes(), 0u);

    TempJournal bad_checksum("bad-checksum-hex");
    {
        std::ofstream out(bad_checksum.path, std::ios::binary | std::ios::trunc);
        out << "V1|0000000000000001|4150502D55|0||"
               "6F72672D41|61646D696E||0000000000000064|"
               "0000000000000001|0|ZZZZZZZZZZZZZZZZ\n";
    }
    SdkAppRegistry bad_checksum_registry(bad_checksum.path);
    EXPECT_EQ(bad_checksum_registry.audit_events().size(), 0u);
    EXPECT_GT(bad_checksum_registry.torn_tail_bytes(), 0u);

    TempJournal separatorless("separatorless");
    {
        std::ofstream out(separatorless.path, std::ios::binary | std::ios::trunc);
        out << checksummed("V1");
    }
    SdkAppRegistry separatorless_registry(separatorless.path);
    EXPECT_EQ(separatorless_registry.audit_events().size(), 0u);
    EXPECT_GT(separatorless_registry.torn_tail_bytes(), 0u);
}

#if defined(__linux__)
TEST(SdkAppRegistryTest, FullJournalDeviceReportsWriteFailure) {
    SdkAppRegistry registry(std::filesystem::path("/dev/full"));
    std::string error;
    EXPECT_FALSE(registry.register_app(make_app("app-full", "org-a"), "admin", 1, error));
    EXPECT_EQ(error, "audit_journal_write_failed");
    EXPECT_EQ(registry.audit_events().size(), 0u);
}
#endif

} // namespace
} // namespace falcon
