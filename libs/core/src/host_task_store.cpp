/**
 * @file host_task_store.cpp
 * @brief MOB-005 memory backend and daemon-independent recovery rules
 */

#include <falcon/host_task_store.hpp>

#include <algorithm>
#include <chrono>
#include <thread>
#include <utility>

namespace falcon {

const char* host_recovery_action_name(HostRecoveryAction action) noexcept {
    switch (action) {
        case HostRecoveryAction::Skip: return "skip";
        case HostRecoveryAction::Start: return "start";
        case HostRecoveryAction::ResumePaused: return "resume_paused";
        case HostRecoveryAction::RestoreTerminal: return "restore_terminal";
        case HostRecoveryAction::MigratedTerminal: return "migrated_terminal";
    }
    return "unknown";
}

bool host_task_is_newer(const HostTaskRecord& candidate,
                        const HostTaskRecord& existing) noexcept {
    return checkpoint_is_newer(candidate.generation, candidate.revision,
                               existing.generation, existing.revision);
}

bool MemoryHostTaskStore::load(std::vector<HostTaskRecord>& out,
                               std::string& error) {
    out.clear();
    out.reserve(records_.size());
    for (const auto& [task_id, record] : records_) out.push_back(record);
    error.clear();
    return true;
}

bool MemoryHostTaskStore::save(const HostTaskRecord& record,
                               std::string& error) {
    const auto it = records_.find(record.checkpoint.task_id);
    if (it != records_.end() && !host_task_is_newer(record, it->second)) {
        error = "stale_checkpoint";
        return false;
    }
    records_[record.checkpoint.task_id] = record;
    error.clear();
    return true;
}

bool MemoryHostTaskStore::erase(TaskId task_id, std::string& error) {
    records_.erase(task_id);
    error.clear();
    return true;
}

bool MemoryHostTaskStore::flush_durable(std::string& error) {
    error.clear();
    return true;
}

RecoveryDecision classify_host_recovery(const HostTaskRecord& raw,
                                        bool listener_ready,
                                        bool dependencies_ready) {
    RecoveryDecision decision;
    decision.task_id = raw.checkpoint.task_id;
    if (!listener_ready) {
        decision.action = HostRecoveryAction::Skip;
        decision.reason_code = "listeners_not_registered";
        return decision;
    }
    if (!dependencies_ready) {
        decision.action = HostRecoveryAction::Skip;
        decision.reason_code = "dependencies_not_ready";
        return decision;
    }
    const bool legacy = raw.schema_version < kHostTaskSchemaVersion;
    const auto status = raw.checkpoint.status;
    if (status == TaskStatus::Completed || status == TaskStatus::Failed ||
        status == TaskStatus::Cancelled) {
        decision.action = legacy ? HostRecoveryAction::MigratedTerminal
                                 : HostRecoveryAction::RestoreTerminal;
        decision.reason_code = legacy ? "legacy_terminal_not_restarted"
                                      : "terminal_not_restarted";
        return decision;
    }
    if (raw.user_paused || status == TaskStatus::Paused) {
        decision.action = HostRecoveryAction::ResumePaused;
        decision.reason_code = legacy ? "legacy_paused_intent_preserved"
                                      : "paused_intent_preserved";
        return decision;
    }
    if (raw.run_requested) {
        decision.action = HostRecoveryAction::Start;
        decision.reason_code = legacy ? "legacy_active_intent_resume"
                                      : "active_intent_resume";
        return decision;
    }
    decision.action = HostRecoveryAction::ResumePaused;
    decision.reason_code = "no_run_requested";
    return decision;
}  // GCOVR_EXCL_LINE

HostRecoveryOutcome HostTaskRecovery::recover(
    IHostTaskStore& store, bool listener_ready, bool dependencies_ready,
    const std::function<std::size_t()>& pending_operations,
    std::uint64_t drain_timeout_ms) {
    HostRecoveryOutcome outcome;
    outcome.ready = listener_ready && dependencies_ready;
    if (!outcome.ready) {
        outcome.error = "recovery_not_ready";
        return outcome;
    }
    if (pending_operations) {
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(drain_timeout_ms);
        std::size_t pending = pending_operations();
        while (pending > 0 && std::chrono::steady_clock::now() < deadline) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            pending = pending_operations();
        }
        outcome.unfinished_operations = pending;
        outcome.quiesced = (pending == 0);
        if (!outcome.quiesced) {
            outcome.error = "quiescence_timeout";
            return outcome;
        }
    } else {
        outcome.quiesced = true;
    }

    std::vector<HostTaskRecord> records;
    if (!store.load(records, outcome.error)) return outcome;
    for (auto record : records) {
        auto decision = classify_host_recovery(record, listener_ready,
                                               dependencies_ready);
        const bool legacy = record.schema_version < kHostTaskSchemaVersion;
        const bool active_without_intent =
            decision.action == HostRecoveryAction::ResumePaused &&
            !record.user_paused &&
            record.checkpoint.status != TaskStatus::Paused &&
            record.checkpoint.status != TaskStatus::Completed &&
            record.checkpoint.status != TaskStatus::Failed &&
            record.checkpoint.status != TaskStatus::Cancelled;
        if (active_without_intent) {
            // ARCH-024 rule 2: restored active statuses degrade to Paused.
            record.checkpoint.status = TaskStatus::Paused;
            record.user_paused = true;
            ++record.revision;
        }
        if (legacy) {
            record.schema_version = kHostTaskSchemaVersion;
            if (record.generation == 0) record.generation = 1;
            if (record.revision == 0) record.revision = 1;
            if (record.checkpoint.status == TaskStatus::Paused) {
                record.user_paused = true;
            }
        }
        if (active_without_intent || legacy) {
            std::string error;
            if (!store.save(record, error)) {
                outcome.error = error;
                return outcome;
            }
        }
        outcome.decisions.push_back(std::move(decision));
    }
    if (!store.flush_durable(outcome.error)) return outcome;
    outcome.error.clear();
    return outcome;
}

} // namespace falcon
