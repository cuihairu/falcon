/**
 * @file sdk_app_registry.cpp
 * @brief SDK-013 append-only application ownership audit journal
 */

#include <falcon/sdk_app_registry.hpp>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <utility>

namespace falcon {

namespace {

constexpr std::uint64_t kFnvaOffset = 14695981039346656037ULL;
constexpr std::uint64_t kFnvaPrime = 1099511628211ULL;

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = kFnvaOffset;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= kFnvaPrime;
    }
    return hash;
}

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

bool parse_hex64(const std::string& text, std::uint64_t& out) {
    if (text.size() != 16) return false;
    auto nibble = [](char c, unsigned& value) {
        if (c >= '0' && c <= '9') { value = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { value = static_cast<unsigned>(c - 'a' + 10); return true; }
        if (c >= 'A' && c <= 'F') { value = static_cast<unsigned>(c - 'A' + 10); return true; }
        return false;
    };
    out = 0;
    for (char c : text) {
        unsigned value = 0;
        if (!nibble(c, value)) return false;
        out = (out << 4) | value;
    }
    return true;
}

std::string hex_text(const std::string& raw) {
    static constexpr char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(raw.size() * 2);
    for (unsigned char c : raw) {
        out.push_back(kDigits[c >> 4]);
        out.push_back(kDigits[c & 0x0f]);
    }
    return out;
}

bool unhex_text(const std::string& text, std::string& raw) {
    if (text.size() % 2 != 0) return false;
    auto nibble = [](char c, unsigned& out) {
        if (c >= '0' && c <= '9') { out = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = static_cast<unsigned>(c - 'a' + 10); return true; }
        if (c >= 'A' && c <= 'F') { out = static_cast<unsigned>(c - 'A' + 10); return true; }
        return false;
    };
    raw.clear();
    raw.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        unsigned hi = 0, lo = 0;
        if (!nibble(text[i], hi) || !nibble(text[i + 1], lo)) return false;
        raw.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::vector<std::string> split_fields(const std::string& line) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const auto sep = line.find('|', start);
        if (sep == std::string::npos) {
            fields.push_back(line.substr(start));
            return fields;
        }
        fields.push_back(line.substr(start, sep - start));
        start = sep + 1;
    }
}

std::string encode_event(const SdkAppAuditEvent& event) {
    std::ostringstream out;
    out << "V1|" << hex64(event.sequence) << '|'
        << hex_text(event.app_id) << '|'
        << static_cast<int>(event.kind) << '|'
        << hex_text(event.from_organization_id) << '|'
        << hex_text(event.to_organization_id) << '|'
        << hex_text(event.actor) << '|'
        << hex_text(event.reason) << '|'
        << hex64(event.timestamp_epoch) << '|'
        << hex64(event.revision) << '|'
        << static_cast<int>(event.initial_status);
    return out.str();
}

bool decode_event(const std::string& line, SdkAppAuditEvent& event) {
    const auto checksum_at = line.rfind('|');
    if (checksum_at == std::string::npos) return false;
    const std::string body = line.substr(0, checksum_at);
    std::uint64_t expected = 0;
    if (!parse_hex64(line.substr(checksum_at + 1), expected) ||
        expected != fnv1a(body)) {
        return false;
    }
    const auto f = split_fields(body);
    if (f.size() != 11 || f[0] != "V1") return false;
    int kind = 0;
    int status = 0;
    try {
        kind = std::stoi(f[3]);
        status = std::stoi(f[10]);
    } catch (...) {
        return false;
    }
    if (kind < 0 || kind > 3 || (status != 0 && status != 1)) return false;
    event = {};
    if (!parse_hex64(f[1], event.sequence) ||
        !unhex_text(f[2], event.app_id) ||
        !unhex_text(f[4], event.from_organization_id) ||
        !unhex_text(f[5], event.to_organization_id) ||
        !unhex_text(f[6], event.actor) ||
        !unhex_text(f[7], event.reason) ||
        !parse_hex64(f[8], event.timestamp_epoch) ||
        !parse_hex64(f[9], event.revision)) {
        return false;
    }
    event.kind = static_cast<SdkAppEventKind>(kind);
    event.initial_status = static_cast<SdkAppStatus>(status);
    return !event.app_id.empty() && event.sequence > 0;
}

void apply_event(const SdkAppAuditEvent& event,
                 std::map<std::string, SdkAppRecord>& apps) {
    switch (event.kind) {
        case SdkAppEventKind::Registered: {
            SdkAppRecord record;
            record.app_id = event.app_id;
            record.organization_id = event.to_organization_id;
            record.status = event.initial_status;
            record.revision = event.revision;
            record.updated_at_epoch = event.timestamp_epoch;
            apps[event.app_id] = std::move(record);
            break;
        }
        case SdkAppEventKind::Disabled:
        case SdkAppEventKind::Reenabled: {
            auto it = apps.find(event.app_id);
            if (it == apps.end()) break;
            it->second.status = (event.kind == SdkAppEventKind::Disabled)
                                    ? SdkAppStatus::Disabled
                                    : SdkAppStatus::Active;
            it->second.revision = event.revision;
            it->second.updated_at_epoch = event.timestamp_epoch;
            break;
        }
        case SdkAppEventKind::OrganizationChanged: {
            auto it = apps.find(event.app_id);
            if (it == apps.end()) break;
            it->second.organization_id = event.to_organization_id;
            it->second.revision = event.revision;
            it->second.updated_at_epoch = event.timestamp_epoch;
            break;
        }
    }
}

} // namespace

const char* sdk_app_event_kind_name(SdkAppEventKind kind) noexcept {
    switch (kind) {
        case SdkAppEventKind::Registered: return "registered";
        case SdkAppEventKind::Disabled: return "disabled";
        case SdkAppEventKind::Reenabled: return "reenabled";
        case SdkAppEventKind::OrganizationChanged: return "organization_changed";
    }
    return "unknown";
}

SdkAppRegistry::SdkAppRegistry(std::filesystem::path journal_path)
    : journal_path_(std::move(journal_path)) {
    load();
}

void SdkAppRegistry::load() {
    if (journal_path_.empty()) return;
    // Only regular files are replayable journals; reading a character device
    // or FIFO here can block forever (for example /dev/full yields endless
    // zero bytes on Linux).
    std::error_code type_ec;
    if (!std::filesystem::is_regular_file(journal_path_, type_ec) || type_ec) return;
    std::ifstream input(journal_path_, std::ios::binary);
    if (!input) return;
    const std::string content((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    std::size_t offset = 0;
    while (offset < content.size()) {
        const auto nl = content.find('\n', offset);
        const std::size_t end = (nl == std::string::npos) ? content.size() : nl;
        std::string line = content.substr(offset, end - offset);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        SdkAppAuditEvent event;
        if (line.empty() || !decode_event(line, event) ||
            event.sequence != events_.size() + 1) {
            torn_tail_bytes_ = content.size() - offset;
            std::error_code ec;
            std::filesystem::resize_file(journal_path_, offset, ec);
            return;
        }
        events_.push_back(event);
        apply_event(event, apps_);
        if (nl == std::string::npos) break;
        offset = nl + 1;
    }
}

bool SdkAppRegistry::append_event(const SdkAppAuditEvent& event,
                                  std::string& error) {
    if (!journal_path_.empty()) {
        const std::string body = encode_event(event);
        const std::string line = body + "|" + hex64(fnv1a(body)) + "\n";
        std::ofstream out(journal_path_, std::ios::binary | std::ios::app);
        if (!out) {
            error = "audit_journal_open_failed";
            return false;
        }
        out.write(line.data(), static_cast<std::streamsize>(line.size()));
        out.flush();
        if (!out) {
            error = "audit_journal_write_failed";
            return false;
        }
    }
    events_.push_back(event);
    apply_event(event, apps_);
    error.clear();
    return true;
}

bool SdkAppRegistry::register_app(const SdkAppRecord& record,
                                  const std::string& actor,
                                  std::uint64_t now_epoch,
                                  std::string& error) {
    if (record.app_id.empty() || record.organization_id.empty()) {
        error = "invalid_app_identity";
        return false;
    }
    if (actor.empty()) {
        error = "missing_actor";
        return false;
    }
    if (apps_.count(record.app_id)) {
        error = "duplicate_app_id";
        return false;
    }
    SdkAppAuditEvent event;
    event.sequence = events_.size() + 1;
    event.app_id = record.app_id;
    event.kind = SdkAppEventKind::Registered;
    event.to_organization_id = record.organization_id;
    event.actor = actor;
    event.reason = record.display_name;
    event.timestamp_epoch = now_epoch;
    event.revision = 1;
    event.initial_status = record.status;
    return append_event(event, error);
}

bool SdkAppRegistry::set_disabled(const std::string& app_id, bool disabled,
                                  const std::string& actor,
                                  std::uint64_t now_epoch,
                                  const std::string& reason,
                                  std::string& error) {
    const auto it = apps_.find(app_id);
    if (it == apps_.end()) {
        error = "unknown_app";
        return false;
    }
    if (actor.empty()) {
        error = "missing_actor";
        return false;
    }
    const bool already_disabled = it->second.status == SdkAppStatus::Disabled;
    if (already_disabled == disabled) {
        error = "no_state_change";
        return false;
    }
    SdkAppAuditEvent event;
    event.sequence = events_.size() + 1;
    event.app_id = app_id;
    event.kind = disabled ? SdkAppEventKind::Disabled
                          : SdkAppEventKind::Reenabled;
    event.from_organization_id = it->second.organization_id;
    event.to_organization_id = it->second.organization_id;
    event.actor = actor;
    event.reason = reason;
    event.timestamp_epoch = now_epoch;
    event.revision = it->second.revision + 1;
    return append_event(event, error);
}

bool SdkAppRegistry::change_organization(
    const std::string& app_id, const std::string& new_organization_id,
    const std::string& actor, std::uint64_t now_epoch,
    const std::string& reason, std::string& error) {
    const auto it = apps_.find(app_id);
    if (it == apps_.end()) {
        error = "unknown_app";
        return false;
    }
    if (actor.empty()) {
        error = "missing_actor";
        return false;
    }
    if (new_organization_id.empty()) {
        error = "invalid_organization";
        return false;
    }
    if (it->second.status == SdkAppStatus::Disabled) {
        error = "app_disabled";
        return false;
    }
    if (it->second.organization_id == new_organization_id) {
        error = "no_state_change";
        return false;
    }
    SdkAppAuditEvent event;
    event.sequence = events_.size() + 1;
    event.app_id = app_id;
    event.kind = SdkAppEventKind::OrganizationChanged;
    event.from_organization_id = it->second.organization_id;
    event.to_organization_id = new_organization_id;
    event.actor = actor;
    event.reason = reason;
    event.timestamp_epoch = now_epoch;
    event.revision = it->second.revision + 1;
    return append_event(event, error);
}

bool SdkAppRegistry::get(const std::string& app_id, SdkAppRecord& out) const {
    const auto it = apps_.find(app_id);
    if (it == apps_.end()) return false;
    out = it->second;
    return true;
}

bool SdkAppRegistry::active_in_organization(
    const std::string& app_id, const std::string& organization_id) const {
    SdkAppRecord record;
    return get(app_id, record) &&
           record.status == SdkAppStatus::Active &&
           record.organization_id == organization_id;
}

std::vector<SdkAppRecord> SdkAppRegistry::apps() const {
    std::vector<SdkAppRecord> result;
    result.reserve(apps_.size());
    for (const auto& [id, record] : apps_) result.push_back(record);
    return result;
}

std::vector<SdkAppAuditEvent> SdkAppRegistry::audit_events(
    const std::string& app_id) const {
    std::vector<SdkAppAuditEvent> result;
    for (const auto& event : events_) {
        if (app_id.empty() || event.app_id == app_id) result.push_back(event);
    }
    return result;
}

} // namespace falcon
