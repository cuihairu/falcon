/**
 * @file tenant_quota_ledger_test.cpp
 * @brief SDK-021 tenant-isolated device, traffic and concurrency quota tests
 */

#include <falcon/tenant_quota_ledger.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

namespace falcon {
namespace {

struct QuotaFixture {
    std::filesystem::path root;
    std::filesystem::path state_dir;

    QuotaFixture()
        : root(std::filesystem::temp_directory_path() /
               ("sdk021-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()))) {
        state_dir = root / "state";
        std::filesystem::create_directories(state_dir);
    }

    ~QuotaFixture() {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }

    static TenantScope scope(const std::string& tenant = "tenant-a",
                             const std::string& app = "app-1",
                             const std::string& swarm = "swarm-1") {
        return {tenant, app, swarm};
    }

    static TenantQuotaPolicy policy(const std::string& tenant = "tenant-a") {
        return {tenant, 2, 1000, 600, 2};
    }

    static TenantQuotaRequest request(const TenantScope& s,
                                      const std::string& device,
                                      const std::string& task,
                                      std::uint64_t bytes,
                                      std::uint64_t now) {
        return {s, device, task, bytes, now};
    }

private:
    static std::uint64_t next_id() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }
};

TEST(TenantQuotaLedgerTest, PolicyValidationRejectsIncompleteLimits) {
    TenantQuotaLedger ledger;
    std::string error;
    EXPECT_FALSE(ledger.set_policy({}, error));
    EXPECT_EQ(error, "invalid_quota_policy");
    auto bad = QuotaFixture::policy();
    bad.window_seconds = 0;
    EXPECT_FALSE(ledger.set_policy(bad, error));
    EXPECT_EQ(error, "invalid_quota_policy");
    bad = QuotaFixture::policy();
    bad.max_concurrent_tasks = 0;
    EXPECT_FALSE(ledger.set_policy(bad, error));
    EXPECT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
    EXPECT_TRUE(ledger.has_policy("tenant-a"));
    EXPECT_FALSE(ledger.has_policy("tenant-b"));
}

TEST(TenantQuotaLedgerTest, DeviceRegistrationEnforcesLimitAndUnregister) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    ASSERT_TRUE(ledger.register_device(s, "dev-2", 101).allowed);
    const auto denied = ledger.register_device(s, "dev-3", 102);
    EXPECT_FALSE(denied.allowed);
    EXPECT_EQ(denied.reason_code, "device_quota_exceeded");
    EXPECT_EQ(denied.usage.devices, 2u);
    EXPECT_EQ(ledger.register_device(s, "dev-1", 103).reason_code,
              "device_already_registered");
    EXPECT_TRUE(ledger.unregister_device(s, "dev-1", 104).allowed);
    EXPECT_TRUE(ledger.register_device(s, "dev-3", 105).allowed);
    EXPECT_EQ(ledger.snapshot(s, 105).devices, 2u);
}

TEST(TenantQuotaLedgerTest, TrafficQuotaEnforcesWindowAndOverflowSafeLimit) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 600, 110)).allowed);
    const auto exceed = ledger.reserve(QuotaFixture::request(s, "dev-1", "t2", 401, 120));
    EXPECT_FALSE(exceed.allowed);
    EXPECT_EQ(exceed.reason_code, "traffic_quota_exceeded");
    EXPECT_EQ(exceed.usage.traffic_bytes, 600u);
    const auto overflow = ledger.reserve(
        QuotaFixture::request(s, "dev-1", "t2",
                              std::numeric_limits<std::uint64_t>::max(), 120));
    EXPECT_EQ(overflow.reason_code, "traffic_quota_exceeded");
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t2", 400, 130)).allowed);
    EXPECT_EQ(ledger.snapshot(s, 130).traffic_bytes, 1000u);
    // Window rollover at now=710 (window_seconds=600 from 110) resets traffic.
    EXPECT_EQ(ledger.snapshot(s, 710).traffic_bytes, 0u);
    ASSERT_TRUE(ledger.release(s, "t1", 700).allowed);
    ASSERT_TRUE(ledger.release(s, "t2", 701).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t3", 900, 710)).allowed);
    EXPECT_EQ(ledger.snapshot(s, 710).traffic_bytes, 900u);
}

TEST(TenantQuotaLedgerTest, ConcurrencyQuotaAndTaskRelease) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 100, 110)).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t2", 100, 111)).allowed);
    const auto denied = ledger.reserve(QuotaFixture::request(s, "dev-1", "t3", 100, 112));
    EXPECT_FALSE(denied.allowed);
    EXPECT_EQ(denied.reason_code, "concurrency_quota_exceeded");
    EXPECT_EQ(denied.usage.concurrent_tasks, 2u);
    EXPECT_EQ(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 100, 113)).reason_code,
              "task_already_active");
    EXPECT_EQ(ledger.release(s, "missing", 114).reason_code, "task_not_active");
    EXPECT_TRUE(ledger.release(s, "t1", 115).allowed);
    EXPECT_EQ(ledger.snapshot(s, 115).concurrent_tasks, 1u);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t3", 100, 116)).allowed);
}

TEST(TenantQuotaLedgerTest, TenantIsolationPreventsCrossTenantLeakage) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy("tenant-a"), error));
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy("tenant-b"), error));
    // Delimiter-like ids must never merge into another tenant's scope.
    const auto a = QuotaFixture::scope("tenant-a", "app|swarm", "swarm-1");
    const auto b = QuotaFixture::scope("tenant-a|swarm", "app", "swarm-1");
    const auto c = QuotaFixture::scope("tenant-b", "app|swarm", "swarm-1");
    EXPECT_NE(encode_tenant_scope(a), encode_tenant_scope(b));
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy("tenant-a|swarm"), error));
    ASSERT_TRUE(ledger.register_device(a, "dev-shared", 100).allowed);
    ASSERT_TRUE(ledger.register_device(b, "dev-shared", 100).allowed);
    ASSERT_TRUE(ledger.register_device(c, "dev-shared", 100).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(a, "dev-shared", "t1", 800, 110)).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(c, "dev-shared", "t1", 800, 110)).allowed);
    EXPECT_EQ(ledger.snapshot(a, 110).traffic_bytes, 800u);
    EXPECT_EQ(ledger.snapshot(c, 110).traffic_bytes, 800u);
    EXPECT_EQ(ledger.snapshot(b, 110).traffic_bytes, 0u);
    EXPECT_EQ(ledger.reserve(QuotaFixture::request(a, "dev-shared", "t2", 300, 111)).reason_code,
              "traffic_quota_exceeded");
    EXPECT_TRUE(ledger.reserve(QuotaFixture::request(c, "dev-shared", "t2", 100, 111)).allowed);
    EXPECT_EQ(ledger.snapshot(a, 111).traffic_bytes, 800u);
    EXPECT_EQ(ledger.snapshot(c, 111).traffic_bytes, 900u);
}

TEST(TenantQuotaLedgerTest, DeviceWithActiveTasksCannotUnregister) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 10, 110)).allowed);
    EXPECT_EQ(ledger.unregister_device(s, "dev-1", 111).reason_code,
              "device_has_active_tasks");
    EXPECT_TRUE(ledger.release(s, "t1", 112).allowed);
    EXPECT_TRUE(ledger.unregister_device(s, "dev-1", 113).allowed);
    EXPECT_EQ(ledger.snapshot(s, 113).devices, 0u);
}

TEST(TenantQuotaLedgerTest, DeniedRequestsHaveZeroSideEffectsAndAreAudited) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
    const auto s = QuotaFixture::scope();
    EXPECT_EQ(ledger.reserve(QuotaFixture::request(s, "missing", "t1", 100, 100)).reason_code,
              "device_not_registered");
    EXPECT_EQ(ledger.reserve(QuotaFixture::request({}, "missing", "t1", 100, 100)).reason_code,
              "invalid_scope");
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    const auto before = ledger.events();
    EXPECT_EQ(ledger.reserve(QuotaFixture::request(s, "dev-1", "", 100, 110)).reason_code,
              "invalid_task_id");
    const auto after = ledger.events();
    ASSERT_EQ(after.size(), before.size() + 1);
    EXPECT_EQ(after.back().reason_code, "invalid_task_id");
    EXPECT_EQ(after.back().action, "reserve");
    EXPECT_EQ(ledger.snapshot(s, 110).traffic_bytes, 0u);
    EXPECT_EQ(ledger.snapshot(s, 110).concurrent_tasks, 0u);
}

TEST(TenantQuotaLedgerTest, TornJournalTailTruncatesAndRebuildsAcrossReopen) {
    QuotaFixture f;
    {
        TenantQuotaLedger ledger(f.state_dir);
        std::string error;
        ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error));
        const auto s = QuotaFixture::scope();
        ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
        ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 600, 110)).allowed);
    }
    {
        std::ofstream out(f.state_dir / "quota-ledger.journal",
                          std::ios::binary | std::ios::app);
        out << "V1|torn-tail\n";
    }
    TenantQuotaLedger reopened(f.state_dir);
    std::string error;
    ASSERT_TRUE(reopened.set_policy(QuotaFixture::policy(), error));
    EXPECT_GT(reopened.torn_tail_bytes(), 0u);
    const auto s = QuotaFixture::scope();
    EXPECT_EQ(reopened.snapshot(s, 110).devices, 1u);
    EXPECT_EQ(reopened.snapshot(s, 110).traffic_bytes, 600u);
    EXPECT_EQ(reopened.snapshot(s, 110).concurrent_tasks, 1u);
    EXPECT_EQ(reopened.reserve(QuotaFixture::request(s, "dev-1", "t2", 401, 120)).reason_code,
              "traffic_quota_exceeded");
    EXPECT_TRUE(reopened.release(s, "t1", 130).allowed);
    EXPECT_TRUE(reopened.unregister_device(s, "dev-1", 140).allowed);
    EXPECT_EQ(reopened.snapshot(s, 140).devices, 0u);

    TenantQuotaLedger reopened2(f.state_dir);
    ASSERT_TRUE(reopened2.set_policy(QuotaFixture::policy(), error));
    EXPECT_EQ(reopened2.snapshot(s, 140).devices, 0u);
    EXPECT_EQ(reopened2.snapshot(s, 140).concurrent_tasks, 0u);
    EXPECT_EQ(reopened2.snapshot(s, 140).traffic_bytes, 600u);
}

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

TEST(TenantQuotaLedgerTest, UnopenableJournalDeniesMutations) {
    QuotaFixture f;
    const auto journal = f.state_dir / "quota-ledger.journal";
    {
        TenantQuotaLedger seed(f.state_dir);
        std::string error;
        ASSERT_TRUE(seed.set_policy(QuotaFixture::policy(), error)) << error;
        ASSERT_TRUE(seed.register_device(QuotaFixture::scope(), "dev-1", 100).allowed);
    }
    std::filesystem::permissions(journal, std::filesystem::perms::owner_read,
                                 std::filesystem::perm_options::replace);
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error)) << error;
    const auto s = QuotaFixture::scope();
    EXPECT_EQ(ledger.unregister_device(s, "dev-1", 110).reason_code,
              "quota_journal_open_failed");
    EXPECT_EQ(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 10, 120)).reason_code,
              "quota_journal_open_failed");
    std::filesystem::permissions(journal,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);
}

TEST(TenantQuotaLedgerTest, UppercaseHexJournalLineIsReplayed) {
    QuotaFixture f;
    const std::string body =
        "V1|0000000000000001|RESERVE|"
        "74656E616E742D61|6170702D31|737761726D2D31|6465762D31|4445562D31|"
        "0000000000000064|0000000000000064";
    std::ostringstream checksum;
    checksum << std::hex << std::uppercase << std::setw(16) << std::setfill('0')
             << fnv1a(body);
    {
        std::ofstream out(f.state_dir / "quota-ledger.journal",
                          std::ios::binary | std::ios::trunc);
        out << body << "|" << checksum.str() << "\n";
    }
    TenantQuotaLedger ledger(f.state_dir);
    EXPECT_EQ(ledger.torn_tail_bytes(), 0u);
    const auto s = QuotaFixture::scope();
    EXPECT_EQ(ledger.snapshot(s, 110).traffic_bytes, 100u);
    EXPECT_EQ(ledger.snapshot(s, 110).concurrent_tasks, 1u);
}

TEST(TenantQuotaLedgerTest, JournallessLedgerReservesAndReleasesWithoutPersistence) {
    TenantQuotaLedger ledger;
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error)) << error;
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    auto reserved = ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 10, 100));
    EXPECT_TRUE(reserved.allowed) << reserved.reason_code;
    EXPECT_EQ(reserved.reason_code, "ok");
    EXPECT_TRUE(ledger.release(s, "t1", 110).allowed);
}

TEST(TenantQuotaLedgerTest, ExpiredWindowResetsBeforeNewReservation) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error)) << error;
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 50, 100)).allowed);
    EXPECT_EQ(ledger.snapshot(s, 200).traffic_bytes, 50u);
    // Window is 600 seconds: epoch 701 starts a fresh window.
    auto reserved = ledger.reserve(QuotaFixture::request(s, "dev-1", "t2", 10, 701));
    EXPECT_TRUE(reserved.allowed) << reserved.reason_code;
    EXPECT_EQ(reserved.usage.traffic_bytes, 10u);
    EXPECT_EQ(reserved.usage.window_start_epoch, 701u);
}

TEST(TenantQuotaLedgerTest, ReleaseDeniesWhenJournalBecomesUnwritable) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error)) << error;
    const auto s = QuotaFixture::scope();
    ASSERT_TRUE(ledger.register_device(s, "dev-1", 100).allowed);
    ASSERT_TRUE(ledger.reserve(QuotaFixture::request(s, "dev-1", "t1", 10, 100)).allowed);

    const auto journal = f.state_dir / "quota-ledger.journal";
    std::filesystem::permissions(journal, std::filesystem::perms::owner_read,
                                 std::filesystem::perm_options::replace);
    const auto released = ledger.release(s, "t1", 110);
    EXPECT_FALSE(released.allowed);
    EXPECT_EQ(released.reason_code, "quota_journal_open_failed");
    std::filesystem::permissions(journal,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);
}

TEST(TenantQuotaLedgerTest, ValidChecksumJournalLinesWithBadFieldsAreDiscarded) {
    const auto checksummed = [](const std::string& body) {
        std::ostringstream checksum;
        checksum << std::hex << std::setw(16) << std::setfill('0') << fnv1a(body);
        return body + "|" + checksum.str() + "\n";
    };
    const std::vector<std::string> malformed = {
        // Short sequence fails parse_hex64 directly.
        "V1|1|RESERVE|74656E616E742D61|6170702D31|"
        "737761726D2D31|6465762D31|7461|0000000000000001|0000000000000064",
        // Odd-length hex scope fails unhex_text directly.
        "V1|0000000000000001|RESERVE|7|6170702D31|"
        "737761726D2D31|6465762D31|7461|0000000000000001|0000000000000064",
        // Short byte/epoch field fails inside the compound decode condition.
        "V1|0000000000000001|RESERVE|74656E616E742D61|"
        "6170702D31|737761726D2D31|6465762D31|7461|1|0000000000000064",
        // Non-hex digits in sequence and in a hex-encoded field.
        "V1|ZZZZZZZZZZZZZZZZ|RESERVE|74656E616E742D61|"
        "6170702D31|737761726D2D31|6465762D31|7461|0000000000000001|0000000000000064",
        "V1|0000000000000001|RESERVE|ZZ|6170702D31|"
        "737761726D2D31|6465762D31|7461|0000000000000001|0000000000000064",
    };
    for (const auto& body : malformed) {
        QuotaFixture f;
        {
            std::ofstream out(f.state_dir / "quota-ledger.journal",
                              std::ios::binary | std::ios::trunc);
            out << checksummed(body);
        }
        TenantQuotaLedger ledger(f.state_dir);
        EXPECT_GT(ledger.torn_tail_bytes(), 0u) << body;
        EXPECT_EQ(ledger.snapshot(QuotaFixture::scope(), 110).traffic_bytes, 0u);
    }
}

#if defined(__linux__)
TEST(TenantQuotaLedgerTest, FullDeviceReportsJournalWriteFailure) {
    QuotaFixture f;
    TenantQuotaLedger ledger(f.state_dir);
    std::string error;
    ASSERT_TRUE(ledger.set_policy(QuotaFixture::policy(), error)) << error;
    ASSERT_TRUE(ledger.register_device(QuotaFixture::scope(), "dev-1", 100).allowed);

    // Swap the replayed journal for a full device after registration so the
    // reserve path observes an append failure instead of a missing device.
    std::error_code ec;
    const auto journal = f.state_dir / "quota-ledger.journal";
    std::filesystem::remove(journal, ec);
    ASSERT_FALSE(ec) << ec.message();
    std::filesystem::create_symlink("/dev/full", journal, ec);
    ASSERT_FALSE(ec) << ec.message();

    const auto decision = ledger.reserve(
        QuotaFixture::request(QuotaFixture::scope(), "dev-1", "task-1", 64, 100));
    EXPECT_FALSE(decision.allowed);
    EXPECT_EQ(decision.reason_code, "quota_journal_write_failed");
}
#endif

} // namespace
} // namespace falcon
