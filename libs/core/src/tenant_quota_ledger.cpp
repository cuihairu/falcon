/**
 * @file tenant_quota_ledger.cpp
 * @brief SDK-021 tenant-isolated quota tracking and enforcement
 */

#include <falcon/tenant_quota_ledger.hpp>

#include <algorithm>
#include <fstream>
#include <iomanip>
#include <iterator>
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

struct JournalEntry {
    std::string kind;
    TenantScope scope;
    std::string device_id;
    std::string task_id;
    std::uint64_t bytes = 0;
    std::uint64_t now_epoch = 0;
};

std::string encode_journal(std::uint64_t sequence, const JournalEntry& entry) {
    std::ostringstream out;
    out << "V1|" << hex64(sequence) << '|' << entry.kind << '|'
        << hex_text(entry.scope.tenant_id) << '|'
        << hex_text(entry.scope.app_id) << '|'
        << hex_text(entry.scope.swarm_id) << '|'
        << hex_text(entry.device_id) << '|'
        << hex_text(entry.task_id) << '|'
        << hex64(entry.bytes) << '|' << hex64(entry.now_epoch);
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
    if (f.size() != 10 || f[0] != "V1") return false;
    std::uint64_t sequence = 0;
    if (!parse_hex64(f[1], sequence) || sequence != expected_sequence) return false;
    out = {};
    out.kind = f[2];
    if (!unhex_text(f[3], out.scope.tenant_id) ||
        !unhex_text(f[4], out.scope.app_id) ||
        !unhex_text(f[5], out.scope.swarm_id) ||
        !unhex_text(f[6], out.device_id) ||
        !unhex_text(f[7], out.task_id) ||
        !parse_hex64(f[8], out.bytes) ||
        !parse_hex64(f[9], out.now_epoch)) {
        return false;
    }
    return valid_tenant_scope(out.scope);
}

} // namespace

TenantQuotaLedger::TenantQuotaLedger(std::filesystem::path state_dir) {
    if (!state_dir.empty()) {
        journal_path_ = std::move(state_dir) / "quota-ledger.journal";
    }
    load();
}

bool TenantQuotaLedger::set_policy(const TenantQuotaPolicy& policy,
                                   std::string& error) {
    if (policy.tenant_id.empty() || policy.max_devices == 0 ||
        policy.max_bytes_per_window == 0 || policy.window_seconds == 0 ||
        policy.max_concurrent_tasks == 0) {
        error = "invalid_quota_policy";
        return false;
    }
    policies_[policy.tenant_id] = policy;
    error.clear();
    return true;
}

bool TenantQuotaLedger::has_policy(const std::string& tenant_id) const {
    return policies_.count(tenant_id) != 0;
}

TenantQuotaUsage TenantQuotaLedger::usage_of(const ScopeState& state,
                                             const TenantQuotaPolicy& policy,
                                             std::uint64_t now_epoch,
                                             bool* window_expired) {
    const bool expired = now_epoch >= state.window_start_epoch &&
                         now_epoch - state.window_start_epoch >= policy.window_seconds;
    if (window_expired) *window_expired = expired;
    return TenantQuotaUsage{
        state.devices.size(),
        expired ? 0ULL : state.traffic_bytes,
        state.active_tasks.size(),
        expired ? now_epoch : state.window_start_epoch,
    };
}

void TenantQuotaLedger::roll_window(ScopeState& state,
                                    const TenantQuotaPolicy& policy,
                                    std::uint64_t now_epoch) {
    bool expired = false;
    usage_of(state, policy, now_epoch, &expired);
    if (expired) {
        state.window_start_epoch = now_epoch;
        state.traffic_bytes = 0;
    }
}

void TenantQuotaLedger::record_event(const std::string& quota_key,
                                     const std::string& action,
                                     const std::string& device_id,
                                     const std::string& task_id,
                                     std::uint64_t bytes,
                                     const std::string& reason_code) {
    TenantQuotaEvent event;
    event.sequence = events_.size() + 1;
    event.quota_key = quota_key;
    event.action = action;
    event.device_id = device_id;
    event.task_id = task_id;
    event.bytes = bytes;
    event.reason_code = reason_code;
    events_.push_back(std::move(event));
}

bool TenantQuotaLedger::append_journal(const std::string& kind,
                                       const TenantScope& scope,
                                       const std::string& device_id,
                                       const std::string& task_id,
                                       std::uint64_t bytes,
                                       std::uint64_t now_epoch,
                                       std::string& error) {
    if (journal_path_.empty()) {
        error.clear();
        return true;
    }
    JournalEntry entry{kind, scope, device_id, task_id, bytes, now_epoch};
    const std::string body = encode_journal(journal_sequence_ + 1, entry);
    const std::string line = body + "|" + hex64(fnv1a(body)) + "\n";
    std::ofstream out(journal_path_, std::ios::binary | std::ios::app);
    if (!out) {
        error = "quota_journal_open_failed";
        return false;
    }
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.flush();
    if (!out) {
        error = "quota_journal_write_failed";
        return false;
    }
    ++journal_sequence_;
    error.clear();
    return true;
}

void TenantQuotaLedger::apply_entry(const std::string& kind,
                                    const TenantScope& scope,
                                    const std::string& device_id,
                                    const std::string& task_id,
                                    std::uint64_t bytes,
                                    std::uint64_t now_epoch) {
    const std::string key = encode_tenant_scope(scope);
    auto& state = states_[key];
    if (state.window_start_epoch == 0) state.window_start_epoch = now_epoch;
    if (kind == "DEV_REG") {
        state.devices.insert(device_id);
    } else if (kind == "DEV_UNREG") {
        state.devices.erase(device_id);
    } else if (kind == "RESERVE") {
        state.active_tasks.insert(task_id);
        state.task_device[task_id] = device_id;
        state.traffic_bytes += bytes;
    } else if (kind == "RELEASE") {
        state.active_tasks.erase(task_id);
        state.task_device.erase(task_id);
    }
}

void TenantQuotaLedger::load() {
    if (journal_path_.empty()) return;
    // Only regular files are replayable journals; character devices and FIFOs
    // can yield endless bytes and block replay (for example /dev/full).
    std::error_code type_ec;
    if (!std::filesystem::is_regular_file(journal_path_, type_ec) || type_ec) return;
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
        apply_entry(entry.kind, entry.scope, entry.device_id, entry.task_id,
                    entry.bytes, entry.now_epoch);
        if (nl == std::string::npos) break;
        offset = nl + 1;
    }
}

TenantQuotaDecision TenantQuotaLedger::register_device(
    const TenantScope& scope, const std::string& device_id,
    std::uint64_t now_epoch) {
    const std::string key = valid_tenant_scope(scope) ? encode_tenant_scope(scope) : "";
    auto deny = [&](const std::string& reason, const ScopeState* state) {
        TenantQuotaDecision decision;
        decision.reason_code = reason;
        decision.quota_key = key;
        if (state) {
            const auto it = policies_.find(scope.tenant_id);
            if (it != policies_.end()) {
                decision.usage = usage_of(*state, it->second, now_epoch);
            }
        }
        record_event(key, "register", device_id, "", 0, reason);
        return decision;
    };
    if (key.empty()) return deny("invalid_scope", nullptr);
    const auto pit = policies_.find(scope.tenant_id);
    if (pit == policies_.end()) return deny("policy_not_found", nullptr);
    if (device_id.empty()) return deny("invalid_device_id", nullptr);
    auto& state = states_[key];
    if (state.devices.count(device_id)) return deny("device_already_registered", &state);
    if (state.devices.size() >= pit->second.max_devices) {
        return deny("device_quota_exceeded", &state);
    }
    std::string error;
    if (!append_journal("DEV_REG", scope, device_id, "", 0, now_epoch, error)) {
        return deny(error, &state);
    }
    roll_window(state, pit->second, now_epoch);
    state.devices.insert(device_id);
    record_event(key, "register", device_id, "", 0, "ok");
    TenantQuotaDecision decision;
    decision.allowed = true;
    decision.reason_code = "ok";
    decision.quota_key = key;
    decision.usage = usage_of(state, pit->second, now_epoch);
    return decision;
}

TenantQuotaDecision TenantQuotaLedger::unregister_device(
    const TenantScope& scope, const std::string& device_id,
    std::uint64_t now_epoch) {
    const std::string key = valid_tenant_scope(scope) ? encode_tenant_scope(scope) : "";
    auto deny = [&](const std::string& reason, const ScopeState* state) {
        TenantQuotaDecision decision;
        decision.reason_code = reason;
        decision.quota_key = key;
        if (state) {
            const auto it = policies_.find(scope.tenant_id);
            if (it != policies_.end()) {
                decision.usage = usage_of(*state, it->second, now_epoch);
            }
        }
        record_event(key, "unregister", device_id, "", 0, reason);
        return decision;
    };
    if (key.empty()) return deny("invalid_scope", nullptr);
    const auto pit = policies_.find(scope.tenant_id);
    if (pit == policies_.end()) return deny("policy_not_found", nullptr);
    if (device_id.empty()) return deny("invalid_device_id", nullptr);
    auto& state = states_[key];
    if (!state.devices.count(device_id)) return deny("device_not_registered", &state);
    for (const auto& [task, owner] : state.task_device) {
        if (owner == device_id) return deny("device_has_active_tasks", &state);
    }
    std::string error;
    if (!append_journal("DEV_UNREG", scope, device_id, "", 0, now_epoch, error)) {
        return deny(error, &state);
    }
    roll_window(state, pit->second, now_epoch);
    state.devices.erase(device_id);
    record_event(key, "unregister", device_id, "", 0, "ok");
    TenantQuotaDecision decision;
    decision.allowed = true;
    decision.reason_code = "ok";
    decision.quota_key = key;
    decision.usage = usage_of(state, pit->second, now_epoch);
    return decision;
}

TenantQuotaDecision TenantQuotaLedger::reserve(const TenantQuotaRequest& request) {
    const std::string key = valid_tenant_scope(request.scope)
                                ? encode_tenant_scope(request.scope)
                                : "";
    auto deny = [&](const std::string& reason, const ScopeState* state) {
        TenantQuotaDecision decision;
        decision.reason_code = reason;
        decision.quota_key = key;
        if (state) {
            const auto it = policies_.find(request.scope.tenant_id);
            if (it != policies_.end()) {
                decision.usage = usage_of(*state, it->second, request.now_epoch);
            }
        }
        record_event(key, "reserve", request.device_id, request.task_id,
                     request.bytes, reason);
        return decision;
    };
    if (key.empty()) return deny("invalid_scope", nullptr);
    const auto pit = policies_.find(request.scope.tenant_id);
    if (pit == policies_.end()) return deny("policy_not_found", nullptr);
    if (request.device_id.empty()) return deny("invalid_device_id", nullptr);
    if (request.task_id.empty()) return deny("invalid_task_id", nullptr);
    auto& state = states_[key];
    if (!state.devices.count(request.device_id)) {
        return deny("device_not_registered", &state);
    }
    const TenantQuotaPolicy& policy = pit->second;
    bool expired = false;
    const TenantQuotaUsage current = usage_of(state, policy, request.now_epoch, &expired);
    if (state.active_tasks.count(request.task_id)) {
        return deny("task_already_active", &state);
    }
    if (current.concurrent_tasks >= policy.max_concurrent_tasks) {
        return deny("concurrency_quota_exceeded", &state);
    }
    if (request.bytes > policy.max_bytes_per_window ||
        current.traffic_bytes > policy.max_bytes_per_window - request.bytes) {
        return deny("traffic_quota_exceeded", &state);
    }
    std::string error;
    if (!append_journal("RESERVE", request.scope, request.device_id,
                        request.task_id, request.bytes, request.now_epoch, error)) {
        return deny(error, &state);
    }
    if (expired) {
        state.window_start_epoch = request.now_epoch;
        state.traffic_bytes = 0;
    }
    state.active_tasks.insert(request.task_id);
    state.task_device[request.task_id] = request.device_id;
    state.traffic_bytes += request.bytes;
    record_event(key, "reserve", request.device_id, request.task_id,
                 request.bytes, "ok");
    TenantQuotaDecision decision;
    decision.allowed = true;
    decision.reason_code = "ok";
    decision.quota_key = key;
    decision.usage = usage_of(state, policy, request.now_epoch);
    return decision;
}

TenantQuotaDecision TenantQuotaLedger::release(const TenantScope& scope,
                                               const std::string& task_id,
                                               std::uint64_t now_epoch) {
    const std::string key = valid_tenant_scope(scope) ? encode_tenant_scope(scope) : "";
    auto deny = [&](const std::string& reason, const ScopeState* state) {
        TenantQuotaDecision decision;
        decision.reason_code = reason;
        decision.quota_key = key;
        if (state) {
            const auto it = policies_.find(scope.tenant_id);
            if (it != policies_.end()) {
                decision.usage = usage_of(*state, it->second, now_epoch);
            }
        }
        record_event(key, "release", "", task_id, 0, reason);
        return decision;
    };
    if (key.empty()) return deny("invalid_scope", nullptr);
    const auto pit = policies_.find(scope.tenant_id);
    if (pit == policies_.end()) return deny("policy_not_found", nullptr);
    auto& state = states_[key];
    if (!state.active_tasks.count(task_id)) return deny("task_not_active", &state);
    std::string error;
    if (!append_journal("RELEASE", scope, "", task_id, 0, now_epoch, error)) {
        return deny(error, &state);
    }
    roll_window(state, pit->second, now_epoch);
    state.active_tasks.erase(task_id);
    state.task_device.erase(task_id);
    record_event(key, "release", "", task_id, 0, "ok");
    TenantQuotaDecision decision;
    decision.allowed = true;
    decision.reason_code = "ok";
    decision.quota_key = key;
    decision.usage = usage_of(state, pit->second, now_epoch);
    return decision;
}

TenantQuotaUsage TenantQuotaLedger::snapshot(const TenantScope& scope,
                                             std::uint64_t now_epoch) const {
    TenantQuotaUsage out;
    if (!valid_tenant_scope(scope)) return out;
    const auto sit = states_.find(encode_tenant_scope(scope));
    if (sit == states_.end()) return out;
    const auto pit = policies_.find(scope.tenant_id);
    if (pit == policies_.end()) {
        out.devices = sit->second.devices.size();
        out.concurrent_tasks = sit->second.active_tasks.size();
        out.traffic_bytes = sit->second.traffic_bytes;
        out.window_start_epoch = sit->second.window_start_epoch;
        return out;
    }
    return usage_of(sit->second, pit->second, now_epoch);
}

std::vector<TenantQuotaEvent> TenantQuotaLedger::events(
    const std::string& quota_key) const {
    std::vector<TenantQuotaEvent> result;
    for (const auto& event : events_) {
        if (quota_key.empty() || event.quota_key == quota_key) {
            result.push_back(event);
        }
    }
    return result;
}

std::size_t TenantQuotaLedger::torn_tail_bytes() const noexcept {
    return torn_tail_bytes_;
}

} // namespace falcon
