/**
 * @file developer_console_test.cpp
 * @brief SDK-020 developer console configuration tests
 */
#include <falcon/developer_console.hpp>
#include <falcon/signed_grant.hpp>

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <iomanip>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct ConsoleFixture {
    std::filesystem::path dir;
    explicit ConsoleFixture(const std::string& tag)
        : dir(std::filesystem::temp_directory_path() /
              ("falcon-sdk020-" + tag)) {
        std::filesystem::remove_all(dir);
        std::filesystem::create_directories(dir);
    }
    ~ConsoleFixture() { std::filesystem::remove_all(dir); }
    std::string path() const { return dir.string(); }
};

falcon::ConsoleScope scope(const std::string& id, const std::string& audience,
                           std::uint64_t ttl = 900u) {
    falcon::ConsoleScope s;
    s.scope_id = id;
    s.audience = audience;
    s.description = "console scope";
    s.max_ttl_seconds = ttl;
    return s;
}

falcon::ConsoleApp app(const std::string& id, const std::string& org,
                       const std::set<std::string>& scopes) {
    falcon::ConsoleApp a;
    a.app_id = id;
    a.organization_id = org;
    a.display_name = "Console App";
    a.allowed_scopes = scopes;
    return a;
}

falcon::ConsoleMember member(const std::string& id, const std::string& org,
                             falcon::ConsoleRole role) {
    falcon::ConsoleMember m;
    m.member_id = id;
    m.organization_id = org;
    m.display_name = "Member " + id;
    m.role = role;
    return m;
}

bool bootstrap(falcon::DeveloperConsole& console, const std::string& org,
               std::string& error) {
    return console.bootstrap(member("owner-1", org, falcon::ConsoleRole::Owner),
                             org, 100u, error);
}

std::string hex_text(const std::string& raw) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    for (unsigned char c : raw) {
        out.push_back(kDigits[c >> 4]);
        out.push_back(kDigits[c & 0x0f]);
    }
    return out;
}

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

void append_journal_line(const std::string& path, std::uint64_t sequence,
                         const std::string& kind, const std::string& org,
                         const std::string& actor, const std::string& target,
                         const std::string& detail) {
    const std::string body =
        "V1|" + hex64(sequence) + "|" + hex_text(kind) + "|" + hex_text(org) +
        "|" + hex_text(actor) + "|" + hex_text(target) + "|" +
        hex_text(detail) + "|" + hex64(100u + sequence);
    std::ofstream out(path, std::ios::binary | std::ios::app);
    out << body << "|" << hex64(fnv1a(body)) << "\n";
}

} // namespace

TEST(DeveloperConsoleTest, JournalReplayRejectsBadMemberScopeFields) {
    ConsoleFixture f("bad-member-scope");
    const auto journal = (f.dir / "developer-console.journal").string();
    append_journal_line(journal, 1u, "BOOTSTRAP", "org-a", "owner-1", "owner-1",
                        hex_text("Owner One") + "|O|A");
    append_journal_line(journal, 2u, "MEMBER_ADD", "org-a", "owner-1", "member-1",
                        hex_text("Member One") + "|V|A");
    append_journal_line(journal, 3u, "MEMBER_GRANT", "org-a", "owner-1",
                        "member-1", "zz|zz");
    falcon::DeveloperConsole console(f.path());
    EXPECT_GT(console.torn_tail_bytes(), 0u) << console.torn_tail_bytes();
    EXPECT_EQ(console.member_count(), 2u);
    const auto* member = console.find_member("member-1", "org-a");
    ASSERT_NE(member, nullptr);
    EXPECT_TRUE(member->app_scopes.empty());
}

TEST(DeveloperConsoleTest, BootstrapOnceAndRoleHierarchy) {
    ConsoleFixture f("bootstrap");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error)) << error;
    EXPECT_EQ(console.member_count(), 1u);
    EXPECT_FALSE(console.bootstrap(
        member("owner-2", "org-a", falcon::ConsoleRole::Owner),
        "org-a", 101u, error));
    EXPECT_EQ(error, "already_bootstrapped");

    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     "owner-1", "org-a", 110u, error)) << error;
    ASSERT_TRUE(console.add_member(
        member("viewer-1", "org-a", falcon::ConsoleRole::Viewer),
        "owner-1", "org-a", 120u, error)) << error;
    EXPECT_FALSE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                    "viewer-1", "org-a", 130u, error));
    EXPECT_EQ(error, "insufficient_role");

    ASSERT_TRUE(console.add_member(
        member("admin-1", "org-a", falcon::ConsoleRole::Admin),
        "owner-1", "org-a", 140u, error)) << error;
    EXPECT_TRUE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                   "admin-1", "org-a", 150u, error));
    EXPECT_FALSE(console.add_member(
        member("owner-2", "org-a", falcon::ConsoleRole::Owner),
        "admin-1", "org-a", 160u, error));
    EXPECT_EQ(error, "insufficient_role");
    EXPECT_FALSE(console.set_member_role("owner-1", "org-a",
                                         falcon::ConsoleRole::Admin,
                                         "admin-1", "org-a", 170u, error));
    EXPECT_EQ(error, "insufficient_role");
}

TEST(DeveloperConsoleTest, ScopeAndAppConfigurationValidation) {
    ConsoleFixture f("scopes");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    EXPECT_FALSE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                    "owner-1", "org-a", 110u, error));
    EXPECT_EQ(error, "unknown_or_disabled_scope");

    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read", 600u),
                                     "owner-1", "org-a", 120u, error)) << error;
    ASSERT_TRUE(console.upsert_scope(scope("content:share", "content:share", 600u),
                                     "owner-1", "org-a", 130u, error)) << error;
    ASSERT_TRUE(console.create_app(
        app("app-1", "org-a", {"content:read"}),
        "owner-1", "org-a", 140u, error)) << error;
    EXPECT_FALSE(console.create_app(
        app("app-1", "org-a", {"content:read"}),
        "owner-1", "org-a", 150u, error));
    EXPECT_EQ(error, "duplicate_app");

    EXPECT_FALSE(console.set_app_scopes("app-1", "org-a", {"unknown:scope"},
                                        "owner-1", "org-a", 160u, error));
    EXPECT_EQ(error, "unknown_or_disabled_scope");
    EXPECT_TRUE(console.set_app_scopes("app-1", "org-a",
                                       {"content:read", "content:share"},
                                       "owner-1", "org-a", 170u, error));
    EXPECT_EQ(console.find_app("app-1", "org-a")->allowed_scopes.size(), 2u);

    auto disabled = scope("content:share", "content:share", 600u);
    disabled.status = falcon::ConsoleStatus::Disabled;
    ASSERT_TRUE(console.upsert_scope(disabled, "owner-1", "org-a", 180u, error)) << error;
    EXPECT_FALSE(console.set_app_scopes("app-1", "org-a", {"content:share"},
                                        "owner-1", "org-a", 190u, error));
    EXPECT_EQ(error, "unknown_or_disabled_scope");
}

TEST(DeveloperConsoleTest, MemberGrantAndIssueGrantSpec) {
    ConsoleFixture f("grants");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read", 900u),
                                     "owner-1", "org-a", 110u, error));
    ASSERT_TRUE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                   "owner-1", "org-a", 120u, error));
    ASSERT_TRUE(console.add_member(
        member("viewer-1", "org-a", falcon::ConsoleRole::Viewer),
        "owner-1", "org-a", 130u, error));

    falcon::ConsoleGrantSpec spec;
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          300u, "owner-1", "org-a", 140u,
                                          spec, error));
    EXPECT_EQ(error, "member_scope_not_granted");

    ASSERT_TRUE(console.grant_member_scope("viewer-1", "app-1", "content:read",
                                           "owner-1", "org-a", 150u, error)) << error;
    ASSERT_TRUE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                         300u, "owner-1", "org-a", 160u,
                                         spec, error)) << error;
    EXPECT_EQ(spec.issuer, "org-a");
    EXPECT_EQ(spec.subject, "viewer-1");
    EXPECT_EQ(spec.audience, "content:read");
    EXPECT_EQ(spec.scope, "content:read");
    EXPECT_EQ(spec.organization_id, "org-a");
    EXPECT_EQ(spec.ttl_seconds, 300u);

    falcon::SignedGrantClaim claim;
    claim.issuer = spec.issuer;
    claim.subject = spec.subject;
    claim.audience = spec.audience;
    claim.scope = spec.scope;
    claim.organization_id = spec.organization_id;
    claim.nonce = "nonce-1";
    claim.issued_at_epoch = 160u;
    claim.expires_at_epoch = 160u + spec.ttl_seconds;
    falcon::SignedGrantClaim decoded;
    ASSERT_TRUE(falcon::decode_signed_grant_payload(
        falcon::encode_signed_grant_payload(claim), decoded));
    EXPECT_EQ(decoded.subject, "viewer-1");

    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          901u, "owner-1", "org-a", 165u,
                                          spec, error));
    EXPECT_EQ(error, "grant_ttl_exceeded");
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          0u, "owner-1", "org-a", 165u,
                                          spec, error));
    EXPECT_EQ(error, "grant_ttl_exceeded");
}

TEST(DeveloperConsoleTest, CrossOrganizationIsolation) {
    ConsoleFixture f("orgs");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     "owner-1", "org-a", 110u, error));
    EXPECT_FALSE(console.create_app(app("app-b", "org-b", {"content:read"}),
                                    "owner-1", "org-a", 120u, error));
    EXPECT_FALSE(console.add_member(
        member("member-b", "org-b", falcon::ConsoleRole::Viewer),
        "owner-1", "org-a", 130u, error));
    EXPECT_FALSE(console.set_app_status("app-a", "org-b",
                                        falcon::ConsoleStatus::Disabled,
                                        "owner-1", "org-a", 140u, error));
    EXPECT_EQ(error, "cross_organization_denied");
    EXPECT_EQ(console.find_app("app-a", "org-b"), nullptr);
    EXPECT_EQ(console.find_member("owner-1", "org-b"), nullptr);
}

TEST(DeveloperConsoleTest, RevocationImmediatelyDeniesIssuance) {
    ConsoleFixture f("revoke");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read", 900u),
                                     "owner-1", "org-a", 110u, error));
    ASSERT_TRUE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                   "owner-1", "org-a", 120u, error));
    ASSERT_TRUE(console.add_member(
        member("viewer-1", "org-a", falcon::ConsoleRole::Viewer),
        "owner-1", "org-a", 130u, error));
    ASSERT_TRUE(console.grant_member_scope("viewer-1", "app-1", "content:read",
                                           "owner-1", "org-a", 140u, error));
    falcon::ConsoleGrantSpec spec;
    ASSERT_TRUE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                         300u, "owner-1", "org-a", 150u,
                                         spec, error));

    ASSERT_TRUE(console.revoke_member_scope("viewer-1", "app-1", "content:read",
                                            "owner-1", "org-a", 160u, error));
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          300u, "owner-1", "org-a", 170u,
                                          spec, error));
    EXPECT_EQ(error, "member_scope_not_granted");

    ASSERT_TRUE(console.grant_member_scope("viewer-1", "app-1", "content:read",
                                           "owner-1", "org-a", 180u, error));
    ASSERT_TRUE(console.set_app_status("app-1", "org-a",
                                       falcon::ConsoleStatus::Disabled,
                                       "owner-1", "org-a", 190u, error));
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          300u, "owner-1", "org-a", 200u,
                                          spec, error));
    EXPECT_EQ(error, "app_disabled");

    ASSERT_TRUE(console.set_app_status("app-1", "org-a",
                                       falcon::ConsoleStatus::Active,
                                       "owner-1", "org-a", 210u, error));
    ASSERT_TRUE(console.set_member_status("viewer-1", "org-a",
                                          falcon::ConsoleStatus::Disabled,
                                          "owner-1", "org-a", 220u, error));
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          300u, "owner-1", "org-a", 230u,
                                          spec, error));
    EXPECT_EQ(error, "member_disabled");
}

TEST(DeveloperConsoleTest, LastOwnerProtected) {
    ConsoleFixture f("owner");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    EXPECT_FALSE(console.set_member_role("owner-1", "org-a",
                                         falcon::ConsoleRole::Admin,
                                         "owner-1", "org-a", 110u, error));
    EXPECT_EQ(error, "last_owner_protected");
    EXPECT_FALSE(console.set_member_status("owner-1", "org-a",
                                           falcon::ConsoleStatus::Disabled,
                                           "owner-1", "org-a", 120u, error));
    EXPECT_EQ(error, "last_owner_protected");
}

TEST(DeveloperConsoleTest, DelimiterInjectionIsJournalSafe) {
    ConsoleFixture f("delim");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    const std::string org = "org|a";
    const std::string owner = "owner|1";
    const std::string app_id = "app|1";
    ASSERT_TRUE(console.bootstrap(
        member(owner, org, falcon::ConsoleRole::Owner), org, 100u, error)) << error;
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     owner, org, 110u, error)) << error;
    ASSERT_TRUE(console.create_app(app(app_id, org, {"content:read"}),
                                   owner, org, 120u, error)) << error;

    falcon::DeveloperConsole reopened(f.path());
    EXPECT_EQ(reopened.torn_tail_bytes(), 0u);
    EXPECT_EQ(reopened.member_count(), 1u);
    EXPECT_EQ(reopened.app_count(), 1u);
    EXPECT_NE(reopened.find_app(app_id, org), nullptr);
    EXPECT_EQ(reopened.find_app("app", org), nullptr);
}

TEST(DeveloperConsoleTest, TornJournalTailTruncatedAndStateRebuilt) {
    ConsoleFixture f("torn");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     "owner-1", "org-a", 110u, error));
    const auto path = f.dir / "developer-console.journal";
    {
        std::ofstream out(path, std::ios::binary | std::ios::app);
        out << "V1|0000000000000003|partial-corrupt-line";
    }
    falcon::DeveloperConsole reopened(f.path());
    EXPECT_GT(reopened.torn_tail_bytes(), 0u);
    EXPECT_EQ(reopened.scope_count(), 1u);
    EXPECT_EQ(reopened.audit_events().size(), 2u);

    EXPECT_TRUE(reopened.create_app(app("app-1", "org-a", {"content:read"}),
                                    "owner-1", "org-a", 130u, error)) << error;
    falcon::DeveloperConsole third(f.path());
    EXPECT_EQ(third.torn_tail_bytes(), 0u);
    EXPECT_EQ(third.app_count(), 1u);
    EXPECT_EQ(third.audit_events().size(), 3u);
}

TEST(DeveloperConsoleTest, AuditEventsReplayedInSequence) {
    ConsoleFixture f("audit");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     "owner-1", "org-a", 110u, error));
    ASSERT_TRUE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                   "owner-1", "org-a", 120u, error));
    falcon::DeveloperConsole reopened(f.path());
    const auto events = reopened.audit_events();
    ASSERT_EQ(events.size(), 3u);
    EXPECT_EQ(events[0].kind, "BOOTSTRAP");
    EXPECT_EQ(events[1].kind, "SCOPE_UPSERT");
    EXPECT_EQ(events[2].kind, "APP_CREATE");
    EXPECT_EQ(events[0].sequence, 1u);
    EXPECT_EQ(events[2].sequence, 3u);
    EXPECT_EQ(events[2].reason_code, "ok");
}

TEST(DeveloperConsoleTest, EnumNamesAndActorAuthorizationErrors) {
    EXPECT_EQ(falcon::console_role_name(falcon::ConsoleRole::Owner), "owner");
    EXPECT_EQ(falcon::console_role_name(falcon::ConsoleRole::Admin), "admin");
    EXPECT_EQ(falcon::console_role_name(falcon::ConsoleRole::Viewer), "viewer");
    EXPECT_EQ(falcon::console_role_name(static_cast<falcon::ConsoleRole>(255)), "unknown");
    EXPECT_EQ(falcon::console_status_name(falcon::ConsoleStatus::Active), "active");
    EXPECT_EQ(falcon::console_status_name(falcon::ConsoleStatus::Disabled), "disabled");

    ConsoleFixture f("actor-errors");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    EXPECT_FALSE(console.upsert_scope(scope("content:read", "content:read"),
                                      "ghost", "org-a", 110u, error));
    EXPECT_EQ(error, "unknown_actor");
    ASSERT_TRUE(bootstrap(console, "org-a", error));
    EXPECT_EQ(console.find_scope("missing"), nullptr);
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     "owner-1", "org-a", 110u, error));
    ASSERT_TRUE(console.add_member(member("viewer-1", "org-a",
                                          falcon::ConsoleRole::Viewer),
                                   "owner-1", "org-a", 115u, error));
    ASSERT_TRUE(console.set_member_status("viewer-1", "org-a",
                                          falcon::ConsoleStatus::Disabled,
                                          "owner-1", "org-a", 116u, error));
    EXPECT_FALSE(console.upsert_scope(scope("content:write", "content:write"),
                                      "viewer-1", "org-a", 117u, error));
    EXPECT_EQ(error, "actor_disabled");
}

TEST(DeveloperConsoleTest, PublicApiRejectsInvalidTargetsAndScopeStates) {
    ConsoleFixture f("api-errors");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    falcon::ConsoleMember bad_owner = member("owner-1", "org-a",
                                             falcon::ConsoleRole::Viewer);
    EXPECT_FALSE(console.bootstrap(bad_owner, "org-a", 100u, error));
    EXPECT_EQ(error, "invalid_bootstrap_owner");
    ASSERT_TRUE(bootstrap(console, "org-a", error));

    auto bad_scope = scope("", "content:read");
    EXPECT_FALSE(console.upsert_scope(bad_scope, "owner-1", "org-a", 105u, error));
    EXPECT_EQ(error, "invalid_scope");
    ASSERT_TRUE(console.upsert_scope(scope("content:read", "content:read"),
                                     "owner-1", "org-a", 110u, error));
    ASSERT_TRUE(console.create_app(app("app-1", "org-a", {"content:read"}),
                                   "owner-1", "org-a", 120u, error));
    ASSERT_TRUE(console.add_member(member("viewer-1", "org-a",
                                          falcon::ConsoleRole::Viewer),
                                   "owner-1", "org-a", 125u, error));
    EXPECT_FALSE(console.add_member(member("viewer-1", "org-a",
                                           falcon::ConsoleRole::Viewer),
                                    "owner-1", "org-a", 126u, error));
    EXPECT_EQ(error, "duplicate_member");

    EXPECT_FALSE(console.grant_member_scope("ghost", "app-1", "content:read",
                                            "owner-1", "org-a", 130u, error));
    EXPECT_EQ(error, "unknown_member");
    EXPECT_FALSE(console.grant_member_scope("viewer-1", "missing", "content:read",
                                            "owner-1", "org-a", 130u, error));
    EXPECT_EQ(error, "unknown_or_disabled_app");
    EXPECT_FALSE(console.grant_member_scope("viewer-1", "app-1", "scope:other",
                                            "owner-1", "org-a", 130u, error));
    EXPECT_EQ(error, "scope_not_allowed_for_app");
    EXPECT_FALSE(console.revoke_member_scope("ghost", "app-1", "content:read",
                                             "owner-1", "org-a", 130u, error));
    EXPECT_EQ(error, "unknown_member");

    falcon::ConsoleGrantSpec spec;
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "scope:other",
                                          60u, "owner-1", "org-a", 140u,
                                          spec, error));
    EXPECT_EQ(error, "unknown_scope");
    auto disabled_scope = scope("content:read", "content:read");
    disabled_scope.status = falcon::ConsoleStatus::Disabled;
    ASSERT_TRUE(console.upsert_scope(disabled_scope,
                                     "owner-1", "org-a", 141u, error));
    EXPECT_FALSE(console.issue_grant_spec("viewer-1", "app-1", "content:read",
                                          60u, "owner-1", "org-a", 143u,
                                          spec, error));
    EXPECT_EQ(error, "scope_disabled");
}

TEST(DeveloperConsoleTest, JournalReplayRejectsMalformedEvents) {
    struct Case {
        std::string kind;
        std::string detail;
    };
    const std::vector<Case> invalid_events = {
        {"BOOTSTRAP", "zz|owner|active"},
        {"BOOTSTRAP", "|owner|active"},
        {"BOOTSTRAP", "zz|O|A"},
        {"SCOPE_UPSERT", "61|62|0000000000000001|active|disabled"},
        {"APP_CREATE", "zz|0000000000000001|"},
        {"APP_STATUS", "disabled"},
        {"APP_SCOPES", "zz"},
        {"MEMBER_ADD", "zz|viewer|active"},
        {"MEMBER_ROLE", "viewer"},
        {"MEMBER_STATUS", "disabled"},
        {"MEMBER_GRANT", "zz|zz"},
        {"MEMBER_REVOKE", "zz|zz"},
        {"UNKNOWN_EVENT", ""},
    };
    int index = 0;
    for (const auto& item : invalid_events) {
        ConsoleFixture f("replay-" + std::to_string(index++));
        append_journal_line((f.dir / "developer-console.journal").string(),
                            1u, item.kind, "org-a", "owner-1", "target-1",
                            item.detail);
        falcon::DeveloperConsole console(f.path());
        EXPECT_GT(console.torn_tail_bytes(), 0u) << item.kind;
        EXPECT_TRUE(console.audit_events().empty()) << item.kind;
        EXPECT_EQ(console.audit_events().size(), 0u);
    }
}

TEST(DeveloperConsoleTest, JournalOpenFailureAndUppercaseChecksumTail) {
    ConsoleFixture f("journal-open");
    std::filesystem::create_directories(f.dir / "developer-console.journal");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    EXPECT_FALSE(bootstrap(console, "org-a", error));
    EXPECT_EQ(error, "journal_open_failed");

    ConsoleFixture upper("upper-checksum");
    const std::string body =
        "V1|0000000000000001|" + hex_text("BOOTSTRAP") + "|" +
        hex_text("org-a") + "|" + hex_text("owner-1") + "|" +
        hex_text("owner-1") + "|" + hex_text("owner|O|active") +
        "|0000000000000064";
    std::ostringstream checksum;
    checksum << std::uppercase << std::hex << std::setw(16) << std::setfill('0')
             << fnv1a(body);
    {
        std::ofstream out(upper.dir / "developer-console.journal",
                          std::ios::binary | std::ios::trunc);
        out << body << "|" << checksum.str() << "\n";
    }
    falcon::DeveloperConsole upper_console(upper.path());
    EXPECT_GT(upper_console.torn_tail_bytes(), 0u);
    EXPECT_TRUE(upper_console.audit_events().empty());
}

TEST(DeveloperConsoleTest, RoleChangeAndScopeNotAllowedForApp) {
    ConsoleFixture f("role-change");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    ASSERT_TRUE(bootstrap(console, "org-a", error)) << error;
    ASSERT_TRUE(console.add_member(member("owner-2", "org-a",
                                          falcon::ConsoleRole::Owner),
                                   "owner-1", "org-a", 100u, error)) << error;
    ASSERT_TRUE(console.set_member_role("owner-1", "org-a",
                                        falcon::ConsoleRole::Admin,
                                        "owner-2", "org-a", 110u, error)) << error;
    const auto* owner = console.find_member("owner-1", "org-a");
    ASSERT_NE(owner, nullptr);
    EXPECT_EQ(owner->role, falcon::ConsoleRole::Admin);

    ASSERT_TRUE(console.upsert_scope(scope("scope-1", "audience-1"),
                                     "owner-2", "org-a", 120u, error)) << error;
    ASSERT_TRUE(console.create_app(app("app-1", "org-a", {}),
                                   "owner-2", "org-a", 130u, error)) << error;
    falcon::ConsoleGrantSpec spec;
    EXPECT_FALSE(console.issue_grant_spec("owner-2", "app-1", "scope-1", 60u,
                                          "owner-2", "org-a", 140u, spec, error));
    EXPECT_EQ(error, "scope_not_allowed_for_app");
}

#if defined(__linux__)
TEST(DeveloperConsoleTest, JournalWriteFailureIsReported) {
    ConsoleFixture f("journal-write-failure");
    std::filesystem::create_symlink("/dev/full",
                                    f.dir / "developer-console.journal");
    falcon::DeveloperConsole console(f.path());
    std::string error;
    EXPECT_FALSE(bootstrap(console, "org-a", error));
    EXPECT_EQ(error, "journal_write_failed");
}
#endif
