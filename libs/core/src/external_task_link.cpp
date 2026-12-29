/**
 * @file external_task_link.cpp
 * @brief MOB-003 checksummed append-only external task association journal
 */

#include <falcon/external_task_link.hpp>

#include <algorithm>
#include <cstdio>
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

std::string to_hex(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

bool from_hex(const std::string& text, std::uint64_t& value) {
    if (text.empty() || text.size() > 16) return false;
    value = 0;
    for (char c : text) {
        unsigned digit = 0;
        if (c >= '0' && c <= '9') digit = static_cast<unsigned>(c - '0');
        else if (c >= 'a' && c <= 'f') digit = static_cast<unsigned>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') digit = static_cast<unsigned>(c - 'A' + 10);
        else return false;
        value = value * 16 + digit;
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

bool unhex_text(const std::string& encoded, std::string& raw) {
    if (encoded.size() % 2 != 0) return false;
    raw.clear();
    raw.reserve(encoded.size() / 2);
    auto nibble = [](char c, unsigned& out) {
        if (c >= '0' && c <= '9') { out = static_cast<unsigned>(c - '0'); return true; }
        if (c >= 'a' && c <= 'f') { out = static_cast<unsigned>(c - 'a' + 10); return true; }
        if (c >= 'A' && c <= 'F') { out = static_cast<unsigned>(c - 'A' + 10); return true; }
        return false;
    };
    for (std::size_t i = 0; i < encoded.size(); i += 2) {
        unsigned hi = 0, lo = 0;
        if (!nibble(encoded[i], hi) || !nibble(encoded[i + 1], lo)) return false;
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

std::string encode_link(const ExternalTaskLink& link) {
    std::ostringstream out;
    out << "V1|" << to_hex(link.task_id) << '|'
        << static_cast<int>(link.backend) << '|'
        << static_cast<int>(link.agent_mode) << '|'
        << hex_text(link.backend_session_id) << '|'
        << hex_text(link.external_task_id) << '|'
        << to_hex(link.generation) << '|'
        << static_cast<int>(link.user_intent) << '|'
        << static_cast<int>(link.state) << '|'
        << to_hex(link.revision) << '|'
        << to_hex(link.observed_bytes);
    return out.str();
}

bool decode_link(const std::string& line, ExternalTaskLink& link) {
    const auto checksum_at = line.rfind('|');
    if (checksum_at == std::string::npos) return false;
    const std::string body = line.substr(0, checksum_at);
    std::uint64_t expected = 0;
    if (!from_hex(line.substr(checksum_at + 1), expected) ||
        fnv1a(body) != expected) {
        return false;
    }
    const auto fields = split_fields(body);
    if (fields.size() != 11 || fields[0] != "V1") return false;
    std::uint64_t task_id = 0, generation = 0, revision = 0, bytes = 0;
    int backend = 0, mode = 0, intent = 0, state = 0;
    if (!from_hex(fields[1], task_id) ||
        !from_hex(fields[6], generation) ||
        !from_hex(fields[9], revision) ||
        !from_hex(fields[10], bytes)) {
        return false;
    }
    try {
        backend = std::stoi(fields[2]);
        mode = std::stoi(fields[3]);
        intent = std::stoi(fields[7]);
        state = std::stoi(fields[8]);
    } catch (...) {
        return false;
    }
    if (backend < 0 || backend > 2 || mode < 0 || mode > 2 ||
        intent < 0 || intent > 2 || state < 0 || state > 4) {
        return false;
    }
    link = {};
    link.task_id = task_id;
    link.backend = static_cast<ExecutionBackendKind>(backend);
    link.agent_mode = static_cast<SystemAgentMode>(mode);
    if (!unhex_text(fields[4], link.backend_session_id) ||
        !unhex_text(fields[5], link.external_task_id)) {
        return false;
    }
    link.generation = generation;
    link.user_intent = static_cast<ExternalLinkUserIntent>(intent);
    link.state = static_cast<ExternalLinkState>(state);
    link.revision = revision;
    link.observed_bytes = bytes;
    return true;
}

} // namespace

const char* external_link_state_name(ExternalLinkState state) noexcept {
    switch (state) {
        case ExternalLinkState::PendingBind: return "pending_bind";
        case ExternalLinkState::Bound: return "bound";
        case ExternalLinkState::Completed: return "completed";
        case ExternalLinkState::Cancelled: return "cancelled";
        case ExternalLinkState::Orphaned: return "orphaned";
    }
    return "unknown";
}

const char* external_link_intent_name(ExternalLinkUserIntent intent) noexcept {
    switch (intent) {
        case ExternalLinkUserIntent::Run: return "run";
        case ExternalLinkUserIntent::Paused: return "paused";
        case ExternalLinkUserIntent::Cancelled: return "cancelled";
    }
    return "unknown";
}

ExternalTaskLinkStore::ExternalTaskLinkStore(
    std::filesystem::path journal_path)
    : journal_path_(std::move(journal_path)) {
    load();
}

void ExternalTaskLinkStore::load() {
    std::ifstream input(journal_path_, std::ios::binary);
    if (!input) return;
    std::string content((std::istreambuf_iterator<char>(input)),
                        std::istreambuf_iterator<char>());
    std::size_t offset = 0;
    while (offset < content.size()) {
        const auto nl = content.find('\n', offset);
        const std::size_t end = (nl == std::string::npos) ? content.size() : nl;
        std::string line = content.substr(offset, end - offset);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        ExternalTaskLink link;
        if (line.empty() || !decode_link(line, link)) {
            torn_tail_bytes_ = content.size() - offset;
            // Truncate the torn / corrupted tail so subsequent appends start clean.
            std::error_code ec;
            std::filesystem::resize_file(journal_path_, offset, ec);
            last_error_ = ec ? "torn_journal_tail_truncate_failed"
                             : "torn_journal_tail_truncated";
            return;
        }
        links_[link.task_id] = std::move(link);
        if (nl == std::string::npos) break;
        offset = nl + 1;
    }
}

bool ExternalTaskLinkStore::persist(const ExternalTaskLink& link) {
    const std::string body = encode_link(link);
    const std::string line = body + "|" + to_hex(fnv1a(body)) + "\n";
    std::ofstream out(journal_path_, std::ios::binary | std::ios::app);
    if (!out) {
        last_error_ = "journal_open_failed";
        return false;
    }
    out.write(line.data(), static_cast<std::streamsize>(line.size()));
    out.flush();
    if (!out) {
        last_error_ = "journal_write_failed";
        return false;
    }
    last_error_.clear();
    return true;
}

bool ExternalTaskLinkStore::is_newer(TaskId task_id, TaskGeneration generation,
                                     std::uint64_t revision) const {
    const auto it = links_.find(task_id);
    if (it == links_.end()) return true;
    const auto& existing = it->second;
    return generation > existing.generation ||
           (generation == existing.generation && revision > existing.revision);
}

bool ExternalTaskLinkStore::record_pending_bind(
    TaskId task_id, ExecutionBackendKind backend, SystemAgentMode agent_mode,
    const std::string& backend_session_id, TaskGeneration generation,
    ExternalLinkUserIntent user_intent) {
    if (task_id == INVALID_TASK_ID || backend_session_id.empty()) {
        last_error_ = "invalid_pending_bind";
        return false;
    }
    const auto it = links_.find(task_id);
    if (it != links_.end()) {
        if (generation < it->second.generation) {
            last_error_ = "stale_generation";
            return false;
        }
        if (it->second.state == ExternalLinkState::Completed ||
            it->second.state == ExternalLinkState::Cancelled) {
            last_error_ = "terminal_link_preserved";
            return false;
        }
    }
    ExternalTaskLink link;
    link.task_id = task_id;
    link.backend = backend;
    link.agent_mode = agent_mode;
    link.backend_session_id = backend_session_id;
    link.generation = generation;
    link.user_intent = user_intent;
    link.state = ExternalLinkState::PendingBind;
    link.revision = (it == links_.end()) ? 1 : it->second.revision + 1;
    if (!persist(link)) return false;
    links_[task_id] = std::move(link);
    return true;
}

bool ExternalTaskLinkStore::bind_external_id(
    TaskId task_id, const std::string& external_task_id,
    TaskGeneration generation) {
    if (external_task_id.empty()) {
        last_error_ = "invalid_external_id";
        return false;
    }
    const auto it = links_.find(task_id);
    if (it == links_.end()) {
        last_error_ = "unknown_task";
        return false;
    }
    if (generation < it->second.generation) {
        last_error_ = "stale_generation";
        return false;
    }
    if (it->second.user_intent == ExternalLinkUserIntent::Cancelled ||
        it->second.state == ExternalLinkState::Cancelled ||
        it->second.state == ExternalLinkState::Completed) {
        last_error_ = "newer_state_preserved";
        return false;
    }
    ExternalTaskLink updated = it->second;
    updated.external_task_id = external_task_id;
    updated.generation = generation;
    updated.state = ExternalLinkState::Bound;
    updated.revision += 1;
    if (!persist(updated)) return false;
    links_[task_id] = std::move(updated);
    return true;
}

bool ExternalTaskLinkStore::update_user_intent(
    TaskId task_id, ExternalLinkUserIntent intent, TaskGeneration generation) {
    const auto it = links_.find(task_id);
    if (it == links_.end()) {
        last_error_ = "unknown_task";
        return false;
    }
    if (generation < it->second.generation) {
        last_error_ = "stale_generation";
        return false;
    }
    if (it->second.state == ExternalLinkState::Cancelled ||
        it->second.state == ExternalLinkState::Completed) {
        last_error_ = "terminal_state_preserved";
        return false;
    }
    ExternalTaskLink updated = it->second;
    updated.generation = generation;
    updated.user_intent = intent;
    if (intent == ExternalLinkUserIntent::Cancelled) {
        updated.state = ExternalLinkState::Cancelled;
    }
    updated.revision += 1;
    if (!persist(updated)) return false;
    links_[task_id] = std::move(updated);
    return true;
}

bool ExternalTaskLinkStore::observe_external_completion(
    TaskId task_id, const std::string& external_task_id,
    TaskGeneration generation, std::uint64_t bytes) {
    const auto it = links_.find(task_id);
    if (it == links_.end()) {
        last_error_ = "unknown_task";
        return false;
    }
    if (it->second.state == ExternalLinkState::Completed) {
        last_error_ = "duplicate_callback";
        return false;
    }
    if (it->second.user_intent == ExternalLinkUserIntent::Cancelled ||
        it->second.state == ExternalLinkState::Cancelled) {
        last_error_ = "cancelled_by_user";
        return false;
    }
    if (external_task_id.empty() ||
        external_task_id != it->second.external_task_id) {
        last_error_ = "external_id_mismatch";
        return false;
    }
    if (generation != it->second.generation) {
        last_error_ = "generation_mismatch";
        return false;
    }
    ExternalTaskLink updated = it->second;
    updated.state = ExternalLinkState::Completed;
    updated.observed_bytes = bytes;
    updated.revision += 1;
    if (!persist(updated)) return false;
    links_[task_id] = std::move(updated);
    return true;
}

std::vector<ReconcileDecision> ExternalTaskLinkStore::reconcile(
    const ExternalTaskProbe& probe) {
    std::vector<ReconcileDecision> decisions;
    if (!probe) {
        for (const auto& [task_id, link] : links_) {
            decisions.push_back({ReconcileDecision::Action::Keep, task_id,
                                 "no_probe"});
        }
        return decisions;
    }
    for (auto& [task_id, link] : links_) {
        if (link.state == ExternalLinkState::Completed) {
            decisions.push_back({ReconcileDecision::Action::Keep, task_id,
                                 "external_completed"});
            continue;
        }
        if (link.state == ExternalLinkState::Cancelled) {
            decisions.push_back({ReconcileDecision::Action::Keep, task_id,
                                 "user_cancelled"});
            continue;
        }
        if (link.state == ExternalLinkState::Orphaned) {
            decisions.push_back({ReconcileDecision::Action::Keep, task_id,
                                 "already_orphaned"});
            continue;
        }
        const ExternalTaskObservation observed = probe(link);
        if (link.state == ExternalLinkState::PendingBind) {
            if (!observed.exists) {
                ExternalTaskLink updated = link;
                updated.state = (link.user_intent == ExternalLinkUserIntent::Cancelled)
                                    ? ExternalLinkState::Cancelled
                                    : ExternalLinkState::Orphaned;
                updated.revision += 1;
                if (persist(updated)) links_[task_id] = std::move(updated);
                decisions.push_back({ReconcileDecision::Action::ClearStale, task_id,
                                     "external_task_missing_before_bind"});
                continue;
            }
            if (observed.completed &&
                link.user_intent != ExternalLinkUserIntent::Cancelled) {
                ExternalTaskLink updated = link;
                updated.state = ExternalLinkState::Completed;
                updated.observed_bytes = observed.bytes;
                updated.revision += 1;
                if (persist(updated)) links_[task_id] = std::move(updated);
                decisions.push_back(
                    {ReconcileDecision::Action::AdoptExternalCompletion, task_id,
                     "external_completed_before_bind_writeback"});
                continue;
            }
            decisions.push_back({ReconcileDecision::Action::RebindPending, task_id,
                                 "pending_external_id_recovered"});
            continue;
        }
        // Bound
        if (!observed.exists) {
            ExternalTaskLink updated = link;
            updated.state = ExternalLinkState::Orphaned;
            updated.revision += 1;
            if (persist(updated)) links_[task_id] = std::move(updated);
            decisions.push_back({ReconcileDecision::Action::ClearStale, task_id,
                                 "external_task_disappeared"});
            continue;
        }
        if (observed.completed) {
            if (link.user_intent == ExternalLinkUserIntent::Cancelled) {
                decisions.push_back({ReconcileDecision::Action::PreserveNewState,
                                     task_id, "cancelled_ignores_completion"});
                continue;
            }
            ExternalTaskLink updated = link;
            updated.state = ExternalLinkState::Completed;
            updated.observed_bytes = observed.bytes;
            updated.revision += 1;
            if (persist(updated)) links_[task_id] = std::move(updated);
            decisions.push_back({ReconcileDecision::Action::AdoptExternalCompletion,
                                 task_id, "external_completed"});
            continue;
        }
        decisions.push_back({ReconcileDecision::Action::Keep, task_id,
                             "external_task_active"});
    }
    return decisions;
}

bool ExternalTaskLinkStore::has(TaskId task_id) const {
    return links_.count(task_id) != 0;
}

bool ExternalTaskLinkStore::get(TaskId task_id, ExternalTaskLink& out) const {
    const auto it = links_.find(task_id);
    if (it == links_.end()) return false;
    out = it->second;
    return true;
}

std::vector<ExternalTaskLink> ExternalTaskLinkStore::all() const {
    std::vector<ExternalTaskLink> result;
    result.reserve(links_.size());
    for (const auto& [task_id, link] : links_) result.push_back(link);
    return result;
}

} // namespace falcon
