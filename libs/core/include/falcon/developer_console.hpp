/**
 * @file developer_console.hpp
 * @brief SDK-020 local developer console configuration for apps, members and scopes
 *
 * Manages organization-scoped apps, members, roles and authorization scopes
 * with an append-only FNV-1a checked journal. Produces SDK-014 compatible
 * SignedGrantClaim inputs without issuing signatures or connecting to a
 * hosted service. All identifiers are hex-encoded before journal serialization
 * to prevent delimiter injection.
 */
#pragma once

#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace falcon {

enum class ConsoleRole { Owner, Admin, Viewer };
enum class ConsoleStatus { Active, Disabled };

std::string console_role_name(ConsoleRole role);
std::string console_status_name(ConsoleStatus status);

struct ConsoleScope {
    std::string scope_id;
    std::string audience;
    std::string description;
    std::uint64_t max_ttl_seconds = 3600ULL;
    ConsoleStatus status = ConsoleStatus::Active;
};

struct ConsoleApp {
    std::string app_id;
    std::string organization_id;
    std::string display_name;
    std::set<std::string> allowed_scopes;
    ConsoleStatus status = ConsoleStatus::Active;
    std::uint64_t created_at_epoch = 0;
};

struct ConsoleMember {
    std::string member_id;
    std::string organization_id;
    std::string display_name;
    ConsoleRole role = ConsoleRole::Viewer;
    ConsoleStatus status = ConsoleStatus::Active;
    // Explicit per-(app, scope) grants for non-Owner/Admin members.
    std::map<std::string, std::set<std::string>> app_scopes;
};

struct ConsoleGrantSpec {
    std::string issuer;
    std::string subject;
    std::string audience;
    std::string scope;
    std::string organization_id;
    std::uint64_t ttl_seconds = 0;
};

struct ConsoleAuditEvent {
    std::uint64_t sequence = 0;
    std::string kind;
    std::string actor_organization_id;
    std::string actor;
    std::string target_id;
    std::string detail;
    std::uint64_t epoch = 0;
    std::string reason_code;
};

class DeveloperConsole {
public:
    explicit DeveloperConsole(const std::string& state_dir);

    /// One-time bootstrap of the first Owner for the initial organization.
    bool bootstrap(const ConsoleMember& owner, const std::string& organization_id,
                   std::uint64_t now_epoch, std::string& error);

    bool upsert_scope(const ConsoleScope& scope, const std::string& actor,
                      const std::string& actor_org, std::uint64_t now_epoch,
                      std::string& error);
    bool create_app(const ConsoleApp& app, const std::string& actor,
                    const std::string& actor_org, std::uint64_t now_epoch,
                    std::string& error);
    bool set_app_status(const std::string& app_id, const std::string& org,
                        ConsoleStatus status, const std::string& actor,
                        const std::string& actor_org, std::uint64_t now_epoch,
                        std::string& error);
    bool set_app_scopes(const std::string& app_id, const std::string& org,
                        const std::set<std::string>& scopes,
                        const std::string& actor, const std::string& actor_org,
                        std::uint64_t now_epoch, std::string& error);
    bool add_member(const ConsoleMember& member, const std::string& actor,
                    const std::string& actor_org, std::uint64_t now_epoch,
                    std::string& error);
    bool set_member_role(const std::string& member_id, const std::string& org,
                         ConsoleRole role, const std::string& actor,
                         const std::string& actor_org, std::uint64_t now_epoch,
                         std::string& error);
    bool set_member_status(const std::string& member_id, const std::string& org,
                           ConsoleStatus status, const std::string& actor,
                           const std::string& actor_org, std::uint64_t now_epoch,
                           std::string& error);
    bool grant_member_scope(const std::string& member_id,
                            const std::string& app_id,
                            const std::string& scope_id,
                            const std::string& actor,
                            const std::string& actor_org,
                            std::uint64_t now_epoch, std::string& error);
    bool revoke_member_scope(const std::string& member_id,
                             const std::string& app_id,
                             const std::string& scope_id,
                             const std::string& actor,
                             const std::string& actor_org,
                             std::uint64_t now_epoch, std::string& error);

    /// Validate active org/app/member/scope and produce a SDK-014 claim input.
    bool issue_grant_spec(const std::string& member_id,
                          const std::string& app_id,
                          const std::string& scope_id,
                          std::uint64_t ttl_seconds,
                          const std::string& actor,
                          const std::string& actor_org,
                          std::uint64_t now_epoch,
                          ConsoleGrantSpec& out, std::string& error);

    [[nodiscard]] const ConsoleApp* find_app(const std::string& app_id,
                                             const std::string& org) const;
    [[nodiscard]] const ConsoleMember* find_member(
        const std::string& member_id, const std::string& org) const;
    [[nodiscard]] const ConsoleScope* find_scope(const std::string& scope_id) const;
    [[nodiscard]] std::size_t app_count() const noexcept { return apps_.size(); }
    [[nodiscard]] std::size_t member_count() const noexcept { return members_.size(); }
    [[nodiscard]] std::size_t scope_count() const noexcept { return scopes_.size(); }
    [[nodiscard]] std::size_t torn_tail_bytes() const noexcept {
        return torn_tail_bytes_;
    }
    [[nodiscard]] std::vector<ConsoleAuditEvent> audit_events() const {
        return events_;
    }

private:
    struct Key {
        std::string org;
        std::string id;
        bool operator<(const Key& other) const {
            if (org != other.org) return org < other.org;
            return id < other.id;
        }
    };

    std::string state_dir_;
    std::uint64_t sequence_ = 0;
    std::size_t torn_tail_bytes_ = 0;
    bool bootstrapped_ = false;
    std::map<std::string, ConsoleScope> scopes_;
    std::map<Key, ConsoleApp> apps_;
    std::map<Key, ConsoleMember> members_;
    std::vector<ConsoleAuditEvent> events_;

    bool authorize_actor(const std::string& actor, const std::string& actor_org,
                         bool require_admin, std::string& error) const;
    bool append_event(const std::string& kind, const std::string& actor_org,
                      const std::string& actor, const std::string& target_id,
                      const std::string& detail, std::uint64_t epoch,
                      std::string& error);
    void load_journal();
    bool apply_event(const ConsoleAuditEvent& event, std::string& error);
};

} // namespace falcon
