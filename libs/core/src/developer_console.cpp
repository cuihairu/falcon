/**
 * @file developer_console.cpp
 * @brief SDK-020 developer console configuration store
 */
#include <falcon/developer_console.hpp>
#include <falcon/signed_grant.hpp>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace falcon {
namespace {

std::string hex_text(const std::string& text) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(text.size() * 2u);
    for (unsigned char ch : text) {
        out += kDigits[ch >> 4];
        out += kDigits[ch & 0x0fu];
    }
    return out;
}

bool unhex_text(const std::string& hex, std::string& out) {
    if (hex.size() % 2u != 0u) return false;
    out.clear();
    out.reserve(hex.size() / 2u);
    auto nibble = [](char ch, unsigned char& value) {
        if (ch >= '0' && ch <= '9') { value = static_cast<unsigned char>(ch - '0'); return true; }
        if (ch >= 'a' && ch <= 'f') { value = static_cast<unsigned char>(ch - 'a' + 10); return true; }
        return false;
    };
    for (std::size_t i = 0; i < hex.size(); i += 2u) {
        unsigned char hi = 0, lo = 0;
        if (!nibble(hex[i], hi) || !nibble(hex[i + 1], lo)) return false;
        out += static_cast<char>((hi << 4) | lo);
    }
    return true;
}

std::string hex64(std::uint64_t value) {
    char buf[17];
    std::snprintf(buf, sizeof(buf), "%016llx",
                  static_cast<unsigned long long>(value));
    return std::string(buf);
}

bool parse_hex64(const std::string& text, std::uint64_t& out) {
    if (text.size() != 16u) return false;
    std::uint64_t value = 0;
    for (char ch : text) {
        unsigned int digit = 0;
        if (ch >= '0' && ch <= '9') digit = static_cast<unsigned int>(ch - '0');
        else if (ch >= 'a' && ch <= 'f') digit = static_cast<unsigned int>(ch - 'a' + 10);
        else return false;
        value = (value << 4) | digit;
    }
    out = value;
    return true;
}

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char ch : text) {
        hash ^= ch;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::vector<std::string> split(const std::string& text, char delimiter) {
    std::vector<std::string> parts;
    std::string current;
    for (char ch : text) {
        if (ch == delimiter) {
            parts.push_back(current);
            current.clear();
        } else {
            current += ch;
        }
    }
    parts.push_back(current);
    return parts;
}

std::string encode_scope_list(const std::set<std::string>& scopes) {
    std::string joined;
    for (const auto& scope : scopes) {
        if (!joined.empty()) joined += ',';
        joined += scope;
    }
    return hex_text(joined);
}

bool decode_scope_list(const std::string& encoded, std::set<std::string>& out) {
    out.clear();
    std::string joined;
    if (!unhex_text(encoded, joined)) return false;
    if (joined.empty()) return true;
    for (const auto& item : split(joined, ',')) {
        if (item.empty()) return false;
        out.insert(item);
    }
    return true;
}

std::string status_token(ConsoleStatus status) {
    return status == ConsoleStatus::Active ? "A" : "D";
}

bool parse_status(const std::string& token, ConsoleStatus& out) {
    if (token == "A") { out = ConsoleStatus::Active; return true; }
    if (token == "D") { out = ConsoleStatus::Disabled; return true; }
    return false;
}

std::string role_token(ConsoleRole role) {
    switch (role) {
        case ConsoleRole::Owner: return "O";
        case ConsoleRole::Admin: return "A";
        case ConsoleRole::Viewer: return "V";
    }
    return "?";
}

bool parse_role(const std::string& token, ConsoleRole& out) {
    if (token == "O") { out = ConsoleRole::Owner; return true; }
    if (token == "A") { out = ConsoleRole::Admin; return true; }
    if (token == "V") { out = ConsoleRole::Viewer; return true; }
    return false;
}

} // namespace

std::string console_role_name(ConsoleRole role) {
    switch (role) {
        case ConsoleRole::Owner: return "owner";
        case ConsoleRole::Admin: return "admin";
        case ConsoleRole::Viewer: return "viewer";
    }
    return "unknown";
}

std::string console_status_name(ConsoleStatus status) {
    return status == ConsoleStatus::Active ? "active" : "disabled";
}

DeveloperConsole::DeveloperConsole(const std::string& state_dir)
    : state_dir_(state_dir) {
    load_journal();
}

bool DeveloperConsole::authorize_actor(const std::string& actor,
                                       const std::string& actor_org,
                                       bool require_admin,
                                       std::string& error) const {
    const auto it = members_.find(Key{actor_org, actor});
    if (it == members_.end()) {
        error = "unknown_actor";
        return false;
    }
    if (it->second.status != ConsoleStatus::Active) {
        error = "actor_disabled";
        return false;
    }
    if (require_admin && it->second.role == ConsoleRole::Viewer) {
        error = "insufficient_role";
        return false;
    }
    return true;
}

bool DeveloperConsole::append_event(const std::string& kind,
                                    const std::string& actor_org,
                                    const std::string& actor,
                                    const std::string& target_id,
                                    const std::string& detail,
                                    std::uint64_t epoch,
                                    std::string& error) {
    const std::uint64_t sequence = sequence_ + 1u;
    const std::string body = "V1|" + hex64(sequence) + "|" +
                             hex_text(kind) + "|" + hex_text(actor_org) + "|" +
                             hex_text(actor) + "|" + hex_text(target_id) + "|" +
                             hex_text(detail) + "|" + hex64(epoch);
    const std::string line = body + "|" + hex64(fnv1a(body)) + "\n";
    std::filesystem::create_directories(state_dir_);
    const auto path = std::filesystem::path(state_dir_) / "developer-console.journal";
    std::ofstream out(path, std::ios::binary | std::ios::app);
    if (!out) {
        error = "journal_open_failed";
        return false;
    }
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.flush();
    if (!out) {
        error = "journal_write_failed";
        return false;
    }
    ConsoleAuditEvent event;
    event.sequence = sequence;
    event.kind = kind;
    event.actor_organization_id = actor_org;
    event.actor = actor;
    event.target_id = target_id;
    event.detail = detail;
    event.epoch = epoch;
    event.reason_code = "ok";
    std::string apply_error;
    if (!apply_event(event, apply_error)) {
        error = "state_apply_failed";
        return false;
    }
    return true;
}

void DeveloperConsole::load_journal() {
    const auto path = std::filesystem::path(state_dir_) / "developer-console.journal";
    // On POSIX an ifstream can open a directory successfully and then throw
    // from underflow while reading it; only regular files hold journal data.
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec)) return;
    std::ifstream in(path, std::ios::binary);
    if (!in) return;
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());
    std::size_t offset = 0;
    while (offset < content.size()) {
        const std::size_t end = content.find('\n', offset);
        if (end == std::string::npos) {
            torn_tail_bytes_ = content.size() - offset;
            break;
        }
        const std::string line = content.substr(offset, end - offset);
        const std::size_t next = end + 1u;
        const auto fields = split(line, '|');
        bool valid = fields.size() == 9u && fields[0] == "V1";
        std::uint64_t seq = 0, epoch = 0, checksum = 0;
        ConsoleAuditEvent event;
        if (valid) {
            valid = parse_hex64(fields[1], seq) && seq == sequence_ + 1u &&
                    parse_hex64(fields[7], epoch) &&
                    parse_hex64(fields[8], checksum);
            const std::string body = line.substr(0, line.size() - 17u);
            valid = valid && checksum == fnv1a(body);
            valid = valid && unhex_text(fields[2], event.kind) &&
                    unhex_text(fields[3], event.actor_organization_id) &&
                    unhex_text(fields[4], event.actor) &&
                    unhex_text(fields[5], event.target_id) &&
                    unhex_text(fields[6], event.detail);
            event.sequence = seq;
            event.epoch = epoch;
            event.reason_code = "ok";
        }
        std::string apply_error;
        if (valid && !apply_event(event, apply_error)) valid = false;
        if (!valid) {
            torn_tail_bytes_ = content.size() - offset;
            break;
        }
        offset = next;
    }
    if (torn_tail_bytes_ > 0) {
        std::ofstream truncate(path, std::ios::binary | std::ios::trunc);
        if (truncate) {
            truncate.write(content.data(), static_cast<std::streamsize>(offset));
        }
    }
}

bool DeveloperConsole::apply_event(const ConsoleAuditEvent& event,
                                   std::string& error) {
    const auto fields = split(event.detail, '|');
    const std::string& org = event.actor_organization_id;
    const Key key{org, event.target_id};
    auto fail = [&](const char* code) {
        error = code;
        return false;
    };
    if (event.kind == "BOOTSTRAP") {
        if (bootstrapped_ || fields.size() != 3u) return fail("bad_bootstrap_event");
        ConsoleRole role;
        ConsoleStatus status;
        if (!parse_role(fields[1], role) || !parse_status(fields[2], status)) {
            return fail("bad_bootstrap_fields");
        }
        ConsoleMember owner;
        owner.member_id = event.target_id;
        owner.organization_id = org;
        if (!unhex_text(fields[0], owner.display_name) ||
            owner.display_name.empty()) {
            return fail("bad_bootstrap_display");
        }
        owner.role = role;
        owner.status = status;
        members_[key] = owner;
        bootstrapped_ = true;
    } else if (event.kind == "SCOPE_UPSERT") {
        if (fields.size() != 5u) return fail("bad_scope_event");
        ConsoleScope scope;
        ConsoleStatus status_a, status_b;
        scope.scope_id = event.target_id;
        if (!unhex_text(fields[0], scope.audience) ||
            !unhex_text(fields[1], scope.description) ||
            !parse_hex64(fields[2], scope.max_ttl_seconds) ||
            !parse_status(fields[3], status_a) ||
            !parse_status(fields[4], status_b) ||
            status_a != status_b) {
            return fail("bad_scope_fields");
        }
        scope.status = status_a;
        scopes_[scope.scope_id] = scope;
    } else if (event.kind == "APP_CREATE") {
        if (fields.size() != 3u) return fail("bad_app_event");
        ConsoleApp app;
        app.app_id = event.target_id;
        app.organization_id = org;
        if (!unhex_text(fields[0], app.display_name) ||
            !parse_hex64(fields[1], app.created_at_epoch) ||
            !decode_scope_list(fields[2], app.allowed_scopes)) {
            return fail("bad_app_fields");
        }
        apps_[key] = app;
    } else if (event.kind == "APP_STATUS") {
        if (fields.size() != 1u) return fail("bad_app_status_event");
        auto it = apps_.find(key);
        if (it == apps_.end() || !parse_status(fields[0], it->second.status)) {
            return fail("unknown_app_for_status");
        }
    } else if (event.kind == "APP_SCOPES") {
        if (fields.size() != 1u) return fail("bad_app_scopes_event");
        auto it = apps_.find(key);
        if (it == apps_.end() ||
            !decode_scope_list(fields[0], it->second.allowed_scopes)) {
            return fail("unknown_app_for_scopes");
        }
    } else if (event.kind == "MEMBER_ADD") {
        if (fields.size() != 3u) return fail("bad_member_event");
        ConsoleMember member;
        member.member_id = event.target_id;
        member.organization_id = org;
        if (!unhex_text(fields[0], member.display_name) ||
            !parse_role(fields[1], member.role) ||
            !parse_status(fields[2], member.status)) {
            return fail("bad_member_fields");
        }
        members_[key] = member;
    } else if (event.kind == "MEMBER_ROLE") {
        if (fields.size() != 1u) return fail("bad_member_role_event");
        auto it = members_.find(key);
        if (it == members_.end() || !parse_role(fields[0], it->second.role)) {
            return fail("unknown_member_for_role");
        }
    } else if (event.kind == "MEMBER_STATUS") {
        if (fields.size() != 1u) return fail("bad_member_status_event");
        auto it = members_.find(key);
        if (it == members_.end() ||
            !parse_status(fields[0], it->second.status)) {
            return fail("unknown_member_for_status");
        }
    } else if (event.kind == "MEMBER_GRANT" || event.kind == "MEMBER_REVOKE") {
        if (fields.size() != 2u) return fail("bad_member_scope_event");
        auto it = members_.find(key);
        if (it == members_.end()) return fail("unknown_member_for_scope");
        std::string app_id, scope_id;
        if (!unhex_text(fields[0], app_id) || !unhex_text(fields[1], scope_id)) {
            return fail("bad_member_scope_fields");
        }
        if (event.kind == "MEMBER_GRANT") {
            it->second.app_scopes[app_id].insert(scope_id);
        } else {
            auto app_it = it->second.app_scopes.find(app_id);
            if (app_it != it->second.app_scopes.end()) {
                app_it->second.erase(scope_id);
                if (app_it->second.empty()) it->second.app_scopes.erase(app_it);
            }
        }
    } else {
        return fail("unknown_event_kind");
    }
    events_.push_back(event);
    sequence_ = event.sequence;
    return true;
}

bool DeveloperConsole::bootstrap(const ConsoleMember& owner,
                                 const std::string& organization_id,
                                 std::uint64_t now_epoch,
                                 std::string& error) {
    if (bootstrapped_) { error = "already_bootstrapped"; return false; }
    if (owner.organization_id != organization_id || owner.member_id.empty() ||
        owner.display_name.empty() || owner.role != ConsoleRole::Owner ||
        owner.status != ConsoleStatus::Active) {
        error = "invalid_bootstrap_owner";
        return false;
    }
    const std::string detail = hex_text(owner.display_name) + "|" +
                               role_token(owner.role) + "|" +
                               status_token(owner.status);
    return append_event("BOOTSTRAP", organization_id, owner.member_id,
                        owner.member_id, detail, now_epoch, error);
}

bool DeveloperConsole::upsert_scope(const ConsoleScope& scope,
                                    const std::string& actor,
                                    const std::string& actor_org,
                                    std::uint64_t now_epoch,
                                    std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (scope.scope_id.empty() || scope.audience.empty() ||
        scope.max_ttl_seconds == 0 ||
        scope.max_ttl_seconds > kMaxSignedGrantLifetimeSeconds) {
        error = "invalid_scope";
        return false;
    }
    const std::string detail = hex_text(scope.audience) + "|" +
                               hex_text(scope.description) + "|" +
                               hex64(scope.max_ttl_seconds) + "|" +
                               status_token(scope.status) + "|" +
                               status_token(scope.status);
    return append_event("SCOPE_UPSERT", actor_org, actor, scope.scope_id,
                        detail, now_epoch, error);
}

bool DeveloperConsole::create_app(const ConsoleApp& app,
                                  const std::string& actor,
                                  const std::string& actor_org,
                                  std::uint64_t now_epoch,
                                  std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (app.organization_id != actor_org || app.app_id.empty() ||
        app.display_name.empty()) {
        error = "invalid_app";
        return false;
    }
    if (apps_.count(Key{actor_org, app.app_id}) != 0u) {
        error = "duplicate_app";
        return false;
    }
    for (const auto& scope : app.allowed_scopes) {
        const auto it = scopes_.find(scope);
        if (it == scopes_.end() || it->second.status != ConsoleStatus::Active) {
            error = "unknown_or_disabled_scope";
            return false;
        }
    }
    const std::string detail = hex_text(app.display_name) + "|" +
                               hex64(now_epoch) + "|" +
                               encode_scope_list(app.allowed_scopes);
    return append_event("APP_CREATE", actor_org, actor, app.app_id,
                        detail, now_epoch, error);
}

bool DeveloperConsole::set_app_status(const std::string& app_id,
                                      const std::string& org,
                                      ConsoleStatus status,
                                      const std::string& actor,
                                      const std::string& actor_org,
                                      std::uint64_t now_epoch,
                                      std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (org != actor_org) { error = "cross_organization_denied"; return false; }
    if (apps_.count(Key{org, app_id}) == 0u) { error = "unknown_app"; return false; }
    return append_event("APP_STATUS", actor_org, actor, app_id,
                        status_token(status), now_epoch, error);
}

bool DeveloperConsole::set_app_scopes(const std::string& app_id,
                                      const std::string& org,
                                      const std::set<std::string>& scopes,
                                      const std::string& actor,
                                      const std::string& actor_org,
                                      std::uint64_t now_epoch,
                                      std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (org != actor_org) { error = "cross_organization_denied"; return false; }
    if (apps_.count(Key{org, app_id}) == 0u) { error = "unknown_app"; return false; }
    for (const auto& scope : scopes) {
        const auto it = scopes_.find(scope);
        if (it == scopes_.end() || it->second.status != ConsoleStatus::Active) {
            error = "unknown_or_disabled_scope";
            return false;
        }
    }
    return append_event("APP_SCOPES", actor_org, actor, app_id,
                        encode_scope_list(scopes), now_epoch, error);
}

bool DeveloperConsole::add_member(const ConsoleMember& member,
                                  const std::string& actor,
                                  const std::string& actor_org,
                                  std::uint64_t now_epoch,
                                  std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (member.organization_id != actor_org || member.member_id.empty() ||
        member.display_name.empty()) {
        error = "invalid_member";
        return false;
    }
    if (members_.count(Key{actor_org, member.member_id}) != 0u) {
        error = "duplicate_member";
        return false;
    }
    const auto actor_it = members_.find(Key{actor_org, actor});
    if (actor_it->second.role != ConsoleRole::Owner &&
        member.role == ConsoleRole::Owner) {
        error = "insufficient_role";
        return false;
    }
    const std::string detail = hex_text(member.display_name) + "|" +
                               role_token(member.role) + "|" +
                               status_token(member.status);
    return append_event("MEMBER_ADD", actor_org, actor, member.member_id,
                        detail, now_epoch, error);
}

bool DeveloperConsole::set_member_role(const std::string& member_id,
                                       const std::string& org,
                                       ConsoleRole role,
                                       const std::string& actor,
                                       const std::string& actor_org,
                                       std::uint64_t now_epoch,
                                       std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (org != actor_org) { error = "cross_organization_denied"; return false; }
    const auto target = members_.find(Key{org, member_id});
    if (target == members_.end()) { error = "unknown_member"; return false; }
    const auto actor_it = members_.find(Key{actor_org, actor});
    if (actor_it->second.role != ConsoleRole::Owner &&
        (target->second.role == ConsoleRole::Owner || role == ConsoleRole::Owner)) {
        error = "insufficient_role";
        return false;
    }
    if (target->second.role == ConsoleRole::Owner &&
        target->second.status == ConsoleStatus::Active &&
        role != ConsoleRole::Owner) {
        std::size_t active_owners = 0;
        for (const auto& entry : members_) {
            if (entry.first.org == org &&
                entry.second.role == ConsoleRole::Owner &&
                entry.second.status == ConsoleStatus::Active) {
                active_owners++;
            }
        }
        if (active_owners <= 1u) { error = "last_owner_protected"; return false; }
    }
    return append_event("MEMBER_ROLE", actor_org, actor, member_id,
                        role_token(role), now_epoch, error);
}

bool DeveloperConsole::set_member_status(const std::string& member_id,
                                         const std::string& org,
                                         ConsoleStatus status,
                                         const std::string& actor,
                                         const std::string& actor_org,
                                         std::uint64_t now_epoch,
                                         std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (org != actor_org) { error = "cross_organization_denied"; return false; }
    const auto target = members_.find(Key{org, member_id});
    if (target == members_.end()) { error = "unknown_member"; return false; }
    if (target->second.role == ConsoleRole::Owner &&
        target->second.status == ConsoleStatus::Active &&
        status == ConsoleStatus::Disabled) {
        std::size_t active_owners = 0;
        for (const auto& entry : members_) {
            if (entry.first.org == org &&
                entry.second.role == ConsoleRole::Owner &&
                entry.second.status == ConsoleStatus::Active) {
                active_owners++;
            }
        }
        if (active_owners <= 1u) { error = "last_owner_protected"; return false; }
    }
    return append_event("MEMBER_STATUS", actor_org, actor, member_id,
                        status_token(status), now_epoch, error);
}

bool DeveloperConsole::grant_member_scope(const std::string& member_id,
                                          const std::string& app_id,
                                          const std::string& scope_id,
                                          const std::string& actor,
                                          const std::string& actor_org,
                                          std::uint64_t now_epoch,
                                          std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (members_.count(Key{actor_org, member_id}) == 0u) {
        error = "unknown_member"; return false;
    }
    const auto app = apps_.find(Key{actor_org, app_id});
    if (app == apps_.end() || app->second.status != ConsoleStatus::Active) {
        error = "unknown_or_disabled_app"; return false;
    }
    const auto scope = scopes_.find(scope_id);
    if (scope == scopes_.end() || scope->second.status != ConsoleStatus::Active ||
        app->second.allowed_scopes.count(scope_id) == 0u) {
        error = "scope_not_allowed_for_app"; return false;
    }
    const std::string detail = hex_text(app_id) + "|" + hex_text(scope_id);
    return append_event("MEMBER_GRANT", actor_org, actor, member_id,
                        detail, now_epoch, error);
}

bool DeveloperConsole::revoke_member_scope(const std::string& member_id,
                                           const std::string& app_id,
                                           const std::string& scope_id,
                                           const std::string& actor,
                                           const std::string& actor_org,
                                           std::uint64_t now_epoch,
                                           std::string& error) {
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    if (members_.count(Key{actor_org, member_id}) == 0u) {
        error = "unknown_member"; return false;
    }
    const std::string detail = hex_text(app_id) + "|" + hex_text(scope_id);
    return append_event("MEMBER_REVOKE", actor_org, actor, member_id,
                        detail, now_epoch, error);
}

bool DeveloperConsole::issue_grant_spec(const std::string& member_id,
                                        const std::string& app_id,
                                        const std::string& scope_id,
                                        std::uint64_t ttl_seconds,
                                        const std::string& actor,
                                        const std::string& actor_org,
                                        std::uint64_t now_epoch,
                                        ConsoleGrantSpec& out,
                                        std::string& error) {
    (void)now_epoch;
    if (!authorize_actor(actor, actor_org, true, error)) return false;
    const auto member = members_.find(Key{actor_org, member_id});
    if (member == members_.end()) { error = "unknown_member"; return false; }
    if (member->second.status != ConsoleStatus::Active) {
        error = "member_disabled"; return false;
    }
    const auto app = apps_.find(Key{actor_org, app_id});
    if (app == apps_.end()) { error = "unknown_app"; return false; }
    if (app->second.status != ConsoleStatus::Active) {
        error = "app_disabled"; return false;
    }
    const auto scope = scopes_.find(scope_id);
    if (scope == scopes_.end()) { error = "unknown_scope"; return false; }
    if (scope->second.status != ConsoleStatus::Active) {
        error = "scope_disabled"; return false;
    }
    if (app->second.allowed_scopes.count(scope_id) == 0u) {
        error = "scope_not_allowed_for_app"; return false;
    }
    if (member->second.role == ConsoleRole::Viewer) {
        const auto grants = member->second.app_scopes.find(app_id);
        if (grants == member->second.app_scopes.end() ||
            grants->second.count(scope_id) == 0u) {
            error = "member_scope_not_granted";
            return false;
        }
    }
    if (ttl_seconds == 0 || ttl_seconds > scope->second.max_ttl_seconds ||
        ttl_seconds > kMaxSignedGrantLifetimeSeconds) {
        error = "grant_ttl_exceeded";
        return false;
    }
    out.issuer = actor_org;
    out.subject = member_id;
    out.audience = scope->second.audience;
    out.scope = scope_id;
    out.organization_id = actor_org;
    out.ttl_seconds = ttl_seconds;
    return true;
}

const ConsoleApp* DeveloperConsole::find_app(const std::string& app_id,
                                             const std::string& org) const {
    const auto it = apps_.find(Key{org, app_id});
    return it == apps_.end() ? nullptr : &it->second;
}

const ConsoleMember* DeveloperConsole::find_member(
    const std::string& member_id, const std::string& org) const {
    const auto it = members_.find(Key{org, member_id});
    return it == members_.end() ? nullptr : &it->second;
}

const ConsoleScope* DeveloperConsole::find_scope(
    const std::string& scope_id) const {
    const auto it = scopes_.find(scope_id);
    return it == scopes_.end() ? nullptr : &it->second;
}

} // namespace falcon
