/**
 * @file plugin_lifecycle_guard.cpp
 * @brief PLUGCAT-005 plugin lifecycle protection and recovery
 */

#include <falcon/drives/plugin_lifecycle_guard.hpp>

#include <falcon/drives/market_manifest.hpp>

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <sstream>
#include <utility>

namespace falcon::drives {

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

std::vector<std::string> split_fields(const std::string& text) {
    std::vector<std::string> fields;
    std::size_t start = 0;
    while (true) {
        const auto sep = text.find('|', start);
        if (sep == std::string::npos) {
            fields.push_back(text.substr(start));
            return fields;
        }
        fields.push_back(text.substr(start, sep - start));
        start = sep + 1;
    }
}

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

struct JournalEntry {
    std::string kind;
    PluginVersion version;
    PluginLifecycleStatus status = PluginLifecycleStatus::Active;
};

std::string encode_journal(std::uint64_t sequence,
                           const JournalEntry& entry) {
    std::ostringstream out;
    out << "V1|" << hex64(sequence) << '|' << entry.kind << '|'
        << hex_text(entry.version.plugin_id) << '|'
        << hex_text(entry.version.version) << '|'
        << hex_text(entry.version.sha256) << '|'
        << hex_text(entry.version.package_path) << '|'
        << hex_text(entry.version.data_path) << '|'
        << static_cast<int>(entry.status);
    return out.str();
}

bool decode_journal(const std::string& line, std::uint64_t expected_sequence,
                    JournalEntry& out) {
    const auto checksum_at = line.rfind('|');
    if (checksum_at == std::string::npos) return false;
    const std::string body = line.substr(0, checksum_at);
    std::uint64_t checksum = 0;
    if (!parse_hex64(line.substr(checksum_at + 1), checksum) ||
        checksum != fnv1a(body)) {
        return false;
    }
    const auto f = split_fields(body);
    if (f.size() != 9 || f[0] != "V1") return false;
    std::uint64_t sequence = 0;
    if (!parse_hex64(f[1], sequence) || sequence != expected_sequence) return false;
    int status = 0;
    try {
        status = std::stoi(f[8]);
    } catch (...) {
        return false;
    }
    if (status < 0 || status > 3) return false;
    out = {};
    out.kind = f[2];
    if (!unhex_text(f[3], out.version.plugin_id) ||
        !unhex_text(f[4], out.version.version) ||
        !unhex_text(f[5], out.version.sha256) ||
        !unhex_text(f[6], out.version.package_path) ||
        !unhex_text(f[7], out.version.data_path)) {
        return false;
    }
    out.status = static_cast<PluginLifecycleStatus>(status);
    return !out.version.plugin_id.empty();
}

LifecycleDecision denied(const std::string& reason) {
    LifecycleDecision decision;
    decision.reason_code = reason;
    return decision;
}

} // namespace

const char* plugin_lifecycle_status_name(PluginLifecycleStatus status) noexcept {
    switch (status) {
        case PluginLifecycleStatus::Active: return "active";
        case PluginLifecycleStatus::Disabled: return "disabled";
        case PluginLifecycleStatus::StagedUpdate: return "staged_update";
        case PluginLifecycleStatus::Uninstalled: return "uninstalled";
    }
    return "unknown";
}

const char* plugin_lifecycle_action_name(PluginLifecycleAction action) noexcept {
    switch (action) {
        case PluginLifecycleAction::Update: return "update";
        case PluginLifecycleAction::Disable: return "disable";
        case PluginLifecycleAction::Enable: return "enable";
        case PluginLifecycleAction::Uninstall: return "uninstall";
        case PluginLifecycleAction::Rollback: return "rollback";
    }
    return "unknown";
}

PluginLifecycleGuard::PluginLifecycleGuard(std::filesystem::path state_dir) {
    if (!state_dir.empty()) {
        journal_path_ = std::move(state_dir) / "plugin-lifecycle.journal";
    }
    load();
}

void PluginLifecycleGuard::apply_entry(const std::string& kind,
                                       const PluginVersion& version,
                                       PluginLifecycleStatus status) {
    (void)status;
    auto& slot = slots_[version.plugin_id];
    slot.plugin_id = version.plugin_id;
    if (kind == "REGISTER") {
        slot.active = version;
        slot.previous = {};
        slot.staged = {};
        slot.status = PluginLifecycleStatus::Active;
        slot.staging_in_progress = false;
    } else if (kind == "STAGE_BEGIN") {
        // The currently active version is the last verified version that a
        // failed restart load must restore.
        slot.previous = slot.active;
        slot.staged = version;
        slot.staging_in_progress = true;
        slot.status = PluginLifecycleStatus::StagedUpdate;
    } else if (kind == "STAGE_COMMIT") {
        slot.previous = slot.active;
        slot.active = version;
        slot.staged = {};
        slot.staging_in_progress = false;
        slot.status = PluginLifecycleStatus::Active;
    } else if (kind == "STAGE_ABORT") {
        slot.staged = {};
        slot.staging_in_progress = false;
        slot.status = slot.active.version.empty()
                          ? PluginLifecycleStatus::Disabled
                          : PluginLifecycleStatus::Active;
    } else if (kind == "ROLLBACK") {
        slot.previous = slot.active;
        slot.active = version;
        slot.staged = {};
        slot.staging_in_progress = false;
        slot.status = PluginLifecycleStatus::Active;
    } else if (kind == "DISABLE") {
        slot.status = PluginLifecycleStatus::Disabled;
    } else if (kind == "ENABLE") {
        slot.status = PluginLifecycleStatus::Active;
    } else if (kind == "UNINSTALL") {
        slot.status = PluginLifecycleStatus::Uninstalled;
        slot.active = {};
        slot.previous = {};
        slot.staged = {};
        slot.staging_in_progress = false;
    }
}

void PluginLifecycleGuard::load() {
    if (journal_path_.empty()) return;
    std::ifstream input(journal_path_, std::ios::binary);
    if (!input) return;
    const std::string content((std::istreambuf_iterator<char>(input)),
                              std::istreambuf_iterator<char>());
    std::size_t offset = 0;
    std::uint64_t sequence = 0;
    while (offset < content.size()) {
        const auto nl = content.find('\n', offset);
        const std::size_t end = (nl == std::string::npos) ? content.size() : nl;
        std::string line = content.substr(offset, end - offset);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        JournalEntry entry;
        if (!decode_journal(line, sequence + 1, entry)) {
            torn_tail_bytes_ = content.size() - offset;
            std::error_code ec;
            std::filesystem::resize_file(journal_path_, offset, ec);
            return;
        }
        ++sequence;
        journal_sequence_ = sequence;
        apply_entry(entry.kind, entry.version, entry.status);
        if (nl == std::string::npos) break;
        offset = nl + 1;
    }
}

bool PluginLifecycleGuard::append_journal(
    const std::string& kind, const PluginVersion& version,
    PluginLifecycleStatus status, std::string& error) {
    if (journal_path_.empty()) {
        error.clear();
        return true;
    }
    JournalEntry entry{kind, version, status};
    const std::string body = encode_journal(journal_sequence_ + 1, entry);
    const std::string line = body + "|" + hex64(fnv1a(body)) + "\n";
    std::ofstream out(journal_path_, std::ios::binary | std::ios::app);
    if (!out) {
        error = "lifecycle_journal_open_failed";
        return false;
    }
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.flush();
    if (!out) {
        error = "lifecycle_journal_write_failed";
        return false;
    }
    ++journal_sequence_;
    error.clear();
    return true;
}

void PluginLifecycleGuard::record_event(PluginLifecycleAction action,
                                        const std::string& plugin_id,
                                        const std::string& from_version,
                                        const std::string& to_version,
                                        const std::string& reason) {
    PluginLifecycleEvent event;
    event.sequence = events_.size() + 1;
    event.plugin_id = plugin_id;
    event.action = action;
    event.from_version = from_version;
    event.to_version = to_version;
    event.reason = reason;
    events_.push_back(std::move(event));
}

LifecycleDecision PluginLifecycleGuard::check_dependencies(
    PluginLifecycleAction action, const PluginDependencies& deps,
    DependencyPolicy policy,
    const std::function<bool()>& cancel_dependencies) const {
    (void)action;
    LifecycleDecision decision;
    decision.reason_code = "ok";
    const bool busy = deps.active_instances > 0 || deps.active_tasks > 0;
    if (!busy) {
        decision.allowed = true;
        return decision;
    }
    switch (policy) {
        case DependencyPolicy::Deny:
            return denied("active_dependencies");
        case DependencyPolicy::Wait:
            return denied("dependencies_pending");
        case DependencyPolicy::Cancel:
            if (cancel_dependencies && cancel_dependencies()) {
                decision.allowed = true;
                decision.dependencies_cancelled = true;
                return decision;
            }
            return denied("cancel_failed");
        case DependencyPolicy::RequireRestart:
            decision.allowed = true;
            decision.requires_restart = true;
            return decision;
    }
    return denied("invalid_dependency_policy");
}

bool PluginLifecycleGuard::register_plugin(const PluginVersion& version,
                                           std::string& error) {
    if (version.plugin_id.empty() || version.version.empty() ||
        version.sha256.empty() || version.package_path.empty()) {
        error = "invalid_plugin_version";
        return false;
    }
    if (slots_.count(version.plugin_id)) {
        error = "duplicate_plugin_id";
        return false;
    }
    const std::string actual = lowercase(sha256_file(version.package_path));
    if (actual.empty() || actual != lowercase(version.sha256)) {
        error = "digest_mismatch";
        return false;
    }
    if (!append_journal("REGISTER", version, PluginLifecycleStatus::Active,
                        error)) {
        return false;
    }
    PluginSlot slot;
    slot.plugin_id = version.plugin_id;
    slot.active = version;
    slot.status = PluginLifecycleStatus::Active;
    slots_.emplace(version.plugin_id, std::move(slot));
    record_event(PluginLifecycleAction::Update, version.plugin_id, "",
                 version.version, "registered");
    error.clear();
    return true;
}

LifecycleDecision PluginLifecycleGuard::update(
    const PluginVersion& candidate, const PluginDependencies& deps,
    DependencyPolicy policy,
    const std::function<bool()>& cancel_dependencies) {
    const auto it = slots_.find(candidate.plugin_id);
    if (it == slots_.end() ||
        it->second.status == PluginLifecycleStatus::Uninstalled) {
        return denied("unknown_plugin");
    }
    if (deps.migration_failed) return denied("migration_failed_unsafe_rollback");
    auto& slot = it->second;
    if (candidate.version == slot.active.version) {
        return denied("no_version_change");
    }
    const std::string actual = lowercase(sha256_file(candidate.package_path));
    if (actual.empty() || actual != lowercase(candidate.sha256)) {
        return denied("digest_mismatch");
    }
    auto decision = check_dependencies(PluginLifecycleAction::Update, deps,
                                       policy, cancel_dependencies);
    if (!decision.allowed) return decision;
    if (policy == DependencyPolicy::RequireRestart) {
        decision.requires_restart = true;
    }
    std::string error;
    if (decision.requires_restart) {
        if (!append_journal("STAGE_BEGIN", candidate,
                            PluginLifecycleStatus::StagedUpdate, error)) {
            return denied(error);
        }
        slot.previous = slot.active;
        slot.staged = candidate;
        slot.staging_in_progress = true;
        slot.status = PluginLifecycleStatus::StagedUpdate;
        record_event(PluginLifecycleAction::Update, candidate.plugin_id,
                     slot.active.version, candidate.version, "staged_for_restart");
    } else {
        if (!append_journal("STAGE_COMMIT", candidate,
                            PluginLifecycleStatus::Active, error)) {
            return denied(error);
        }
        slot.previous = slot.active;
        slot.active = candidate;
        slot.staged = {};
        slot.staging_in_progress = false;
        slot.status = PluginLifecycleStatus::Active;
        record_event(PluginLifecycleAction::Update, candidate.plugin_id,
                     slot.previous.version, candidate.version, "updated");
    }
    decision.active_version = slot.active.version;
    decision.previous_version = slot.previous.version;
    decision.staged_version = slot.staged.version;
    return decision;
}

bool PluginLifecycleGuard::confirm_restart_load(const std::string& plugin_id,
                                                bool load_ok,
                                                std::string& error) {
    const auto it = slots_.find(plugin_id);
    if (it == slots_.end() || it->second.staged.version.empty()) {
        error = "no_staged_version";
        return false;
    }
    auto& slot = it->second;
    if (load_ok) {
        if (!append_journal("STAGE_COMMIT", slot.staged,
                            PluginLifecycleStatus::Active, error)) {
            return false;
        }
        const std::string from = slot.active.version;
        slot.previous = slot.active;
        slot.active = slot.staged;
        slot.staged = {};
        slot.staging_in_progress = false;
        slot.status = PluginLifecycleStatus::Active;
        record_event(PluginLifecycleAction::Update, plugin_id, from,
                     slot.active.version, "restart_load_ok");
    } else {
        const std::string staged_version = slot.staged.version;
        // The staged version never became active, so the active verified
        // version is what must remain loaded after a failed restart load.
        if (slot.active.version.empty()) {
            if (!append_journal("DISABLE", slot.active,
                                PluginLifecycleStatus::Disabled, error)) {
                return false;
            }
            slot.status = PluginLifecycleStatus::Disabled;
            slot.staged = {};
            slot.staging_in_progress = false;
            record_event(PluginLifecycleAction::Rollback, plugin_id,
                         staged_version, "", "load_failed_no_previous_version");
        } else {
            const PluginVersion restored = slot.active;
            if (!append_journal("ROLLBACK", restored,
                                PluginLifecycleStatus::Active, error)) {
                return false;
            }
            slot.active = restored;
            slot.staged = {};
            slot.staging_in_progress = false;
            slot.status = PluginLifecycleStatus::Active;
            record_event(PluginLifecycleAction::Rollback, plugin_id,
                         staged_version, restored.version,
                         "restart_load_failed");
        }
    }
    error.clear();
    return true;
}

bool PluginLifecycleGuard::recover_interrupted_staging(std::string& error) {
    bool recovered = false;
    for (auto& [id, slot] : slots_) {
        if (!slot.staging_in_progress && slot.staged.version.empty()) continue;
        if (!append_journal("STAGE_ABORT", slot.active,
                            PluginLifecycleStatus::Active, error)) {
            return false;
        }
        const std::string discarded = slot.staged.version;
        slot.staged = {};
        slot.staging_in_progress = false;
        slot.status = slot.active.version.empty()
                          ? PluginLifecycleStatus::Disabled
                          : PluginLifecycleStatus::Active;
        record_event(PluginLifecycleAction::Rollback, id, discarded,
                     slot.active.version, "interrupted_staging_discarded");
        recovered = true;
    }
    error.clear();
    (void)recovered;
    return true;
}

LifecycleDecision PluginLifecycleGuard::disable(
    const std::string& plugin_id, const PluginDependencies& deps,
    DependencyPolicy policy,
    const std::function<bool()>& cancel_dependencies) {
    const auto it = slots_.find(plugin_id);
    if (it == slots_.end() ||
        it->second.status == PluginLifecycleStatus::Uninstalled) {
        return denied("unknown_plugin");
    }
    if (it->second.status == PluginLifecycleStatus::Disabled) {
        return denied("already_disabled");
    }
    auto decision = check_dependencies(PluginLifecycleAction::Disable, deps,
                                       policy, cancel_dependencies);
    if (!decision.allowed || decision.requires_restart) {
        if (decision.allowed && decision.requires_restart) {
            return denied("requires_restart_not_supported");
        }
        return decision;
    }
    std::string error;
    if (!append_journal("DISABLE", it->second.active,
                        PluginLifecycleStatus::Disabled, error)) {
        return denied(error);
    }
    it->second.status = PluginLifecycleStatus::Disabled;
    it->second.staged = {};
    it->second.staging_in_progress = false;
    record_event(PluginLifecycleAction::Disable, plugin_id,
                 it->second.active.version, "", "disabled");
    decision.active_version = it->second.active.version;
    return decision;
}

LifecycleDecision PluginLifecycleGuard::enable(const std::string& plugin_id) {
    const auto it = slots_.find(plugin_id);
    if (it == slots_.end() ||
        it->second.status == PluginLifecycleStatus::Uninstalled) {
        return denied("unknown_plugin");
    }
    if (it->second.status != PluginLifecycleStatus::Disabled) {
        return denied("not_disabled");
    }
    if (it->second.active.version.empty()) return denied("no_verified_version");
    std::string error;
    if (!append_journal("ENABLE", it->second.active,
                        PluginLifecycleStatus::Active, error)) {
        return denied(error);
    }
    it->second.status = PluginLifecycleStatus::Active;
    record_event(PluginLifecycleAction::Enable, plugin_id, "",
                 it->second.active.version, "enabled");
    LifecycleDecision decision;
    decision.allowed = true;
    decision.reason_code = "ok";
    decision.active_version = it->second.active.version;
    return decision;
}

LifecycleDecision PluginLifecycleGuard::uninstall(
    const std::string& plugin_id, const PluginDependencies& deps,
    DependencyPolicy policy,
    const std::function<bool()>& cancel_dependencies) {
    const auto it = slots_.find(plugin_id);
    if (it == slots_.end() ||
        it->second.status == PluginLifecycleStatus::Uninstalled) {
        return denied("unknown_plugin");
    }
    auto decision = check_dependencies(PluginLifecycleAction::Uninstall, deps,
                                       policy, cancel_dependencies);
    if (!decision.allowed || decision.requires_restart) {
        if (decision.allowed && decision.requires_restart) {
            return denied("requires_restart_not_supported");
        }
        return decision;
    }
    auto& slot = it->second;
    std::error_code ec;
    // Only the plugin's own package files are removed; data_path, user
    // downloads and other plugins' directories are never touched.
    if (!slot.active.package_path.empty()) {
        std::filesystem::remove(slot.active.package_path, ec);
    }
    if (!slot.staged.package_path.empty()) {
        std::filesystem::remove(slot.staged.package_path, ec);
    }
    const std::string removed_version = slot.active.version;
    std::string error;
    if (!append_journal("UNINSTALL", slot.active,
                        PluginLifecycleStatus::Uninstalled, error)) {
        return denied(error);
    }
    slot.status = PluginLifecycleStatus::Uninstalled;
    slot.active = {};
    slot.previous = {};
    slot.staged = {};
    slot.staging_in_progress = false;
    record_event(PluginLifecycleAction::Uninstall, plugin_id, removed_version,
                 "", "uninstalled");
    return decision;
}

LifecycleDecision PluginLifecycleGuard::rollback(
    const std::string& plugin_id, const PluginDependencies& deps,
    DependencyPolicy policy,
    const std::function<bool()>& cancel_dependencies) {
    const auto it = slots_.find(plugin_id);
    if (it == slots_.end() ||
        it->second.status == PluginLifecycleStatus::Uninstalled) {
        return denied("unknown_plugin");
    }
    if (deps.migration_failed) return denied("migration_failed_unsafe_rollback");
    auto& slot = it->second;
    if (slot.previous.version.empty()) return denied("no_previous_version");
    auto decision = check_dependencies(PluginLifecycleAction::Rollback, deps,
                                       policy, cancel_dependencies);
    if (!decision.allowed || decision.requires_restart) {
        if (decision.allowed && decision.requires_restart) {
            return denied("requires_restart_not_supported");
        }
        return decision;
    }
    const PluginVersion restored = slot.previous;
    const std::string from = slot.active.version;
    std::string error;
    if (!append_journal("ROLLBACK", restored, PluginLifecycleStatus::Active,
                        error)) {
        return denied(error);
    }
    slot.active = restored;
    slot.previous = PluginVersion{plugin_id, from, "", "", ""};
    slot.staged = {};
    slot.staging_in_progress = false;
    slot.status = PluginLifecycleStatus::Active;
    record_event(PluginLifecycleAction::Rollback, plugin_id, from,
                 restored.version, "rolled_back");
    decision.active_version = restored.version;
    decision.previous_version = from;
    return decision;
}

bool PluginLifecycleGuard::get_slot(const std::string& plugin_id,
                                    PluginSlot& out) const {
    const auto it = slots_.find(plugin_id);
    if (it == slots_.end()) return false;
    out = it->second;
    return true;
}

std::vector<PluginLifecycleEvent> PluginLifecycleGuard::events(
    const std::string& plugin_id) const {
    std::vector<PluginLifecycleEvent> result;
    for (const auto& event : events_) {
        if (plugin_id.empty() || event.plugin_id == plugin_id) {
            result.push_back(event);
        }
    }
    return result;
}

std::size_t PluginLifecycleGuard::staging_in_progress_count() const {
    std::size_t count = 0;
    for (const auto& [id, slot] : slots_) {
        if (slot.staging_in_progress) ++count;
    }
    return count;
}

} // namespace falcon::drives
