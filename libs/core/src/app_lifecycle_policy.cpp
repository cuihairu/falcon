/**
 * @file app_lifecycle_policy.cpp
 * @brief MOB-007 lifecycle transitions, checkpointing and system-owned rebind
 */

#include <falcon/app_lifecycle_policy.hpp>

#include <algorithm>
#include <utility>

namespace falcon {

const char* app_lifecycle_state_name(AppLifecycleState state) noexcept {
    switch (state) {
        case AppLifecycleState::Foreground: return "foreground";
        case AppLifecycleState::Background: return "background";
        case AppLifecycleState::ExecutionBudgetExpired: return "execution_budget_expired";
        case AppLifecycleState::ProcessTerminated: return "process_terminated";
    }
    return "unknown";
}

const char* lifecycle_action_name(LifecycleAction action) noexcept {
    switch (action) {
        case LifecycleAction::Continue: return "continue";
        case LifecycleAction::SaveCheckpoint: return "save_checkpoint";
        case LifecycleAction::PauseAndCheckpoint: return "pause_and_checkpoint";
        case LifecycleAction::Resume: return "resume";
        case LifecycleAction::SuspendForSystemOwnership: return "suspend_for_system_ownership";
        case LifecycleAction::Skip: return "skip";
    }
    return "unknown";
}

AppLifecycleController::AppLifecycleController(
    IHostTaskStore& task_store, ExternalTaskLinkStore& link_store,
    LifecyclePolicyConfig config)
    : task_store_(task_store), link_store_(link_store), config_(config) {}

void AppLifecycleController::mark_user_paused(TaskId task_id) {
    user_paused_.insert(task_id);
    policy_paused_.erase(task_id);
    std::vector<HostTaskRecord> records;
    if (!task_store_.load(records, last_error_)) return;
    for (auto& record : records) {
        if (record.checkpoint.task_id != task_id) continue;
        record.checkpoint.status = TaskStatus::Paused;
        record.user_paused = true;
        record.run_requested = false;
        ++record.revision;
        save_task(record);
        task_store_.flush_durable(last_error_);
        return;
    }
}

void AppLifecycleController::mark_user_resumed(TaskId task_id) {
    user_paused_.erase(task_id);
    std::vector<HostTaskRecord> records;
    if (!task_store_.load(records, last_error_)) return;
    for (auto& record : records) {
        if (record.checkpoint.task_id != task_id) continue;
        record.checkpoint.status = TaskStatus::Pending;
        record.user_paused = false;
        record.run_requested = true;
        ++record.revision;
        save_task(record);
        task_store_.flush_durable(last_error_);
        return;
    }
}

bool AppLifecycleController::is_user_paused(TaskId task_id) const {
    return user_paused_.count(task_id) != 0;
}

bool AppLifecycleController::save_task(const HostTaskRecord& record) {
    if (!task_store_.save(record, last_error_)) return false;
    return true;
}

bool AppLifecycleController::update_checkpoint(
    TaskId task_id, std::uint64_t bytes_downloaded, TaskGeneration generation,
    std::string& error) {
    std::vector<HostTaskRecord> records;
    if (!task_store_.load(records, error)) return false;
    const auto it = std::find_if(records.begin(), records.end(),
                                 [task_id](const HostTaskRecord& r) {
                                     return r.checkpoint.task_id == task_id;
                                 });
    HostTaskRecord record;
    if (it != records.end()) {
        if (generation < it->generation) {
            error = "stale_generation";
            return false;
        }
        record = *it;
        if (generation > record.generation) record.revision = 0;
        record.generation = generation;
    } else {
        record.checkpoint.task_id = task_id;
        record.checkpoint.url = "https://example.invalid/mob007";
        record.checkpoint.output_path = "C:/downloads/mob007.bin";
        record.generation = generation;
    }
    record.checkpoint.downloaded_bytes = bytes_downloaded;
    ++record.revision;
    if (!save_task(record)) {
        error = last_error_;
        return false;
    }
    return task_store_.flush_durable(error);
}

bool AppLifecycleController::is_system_owned(TaskId task_id) const {
    ExternalTaskLink link;
    return link_store_.get(task_id, link) &&
           link.backend == ExecutionBackendKind::SystemTransferAgent &&
           link.agent_mode == SystemAgentMode::SystemOwned &&
           link.state != ExternalLinkState::Cancelled &&
           link.state != ExternalLinkState::Orphaned;
}

std::vector<LifecycleDecision> AppLifecycleController::on_event(
    const LifecycleEvent& event, const std::vector<TaskId>& active_tasks) {
    std::vector<LifecycleDecision> decisions;
    std::vector<HostTaskRecord> records;
    if (!task_store_.load(records, last_error_)) return decisions;
    bool mutated = false;

    for (const TaskId task_id : active_tasks) {
        LifecycleDecision decision;
        decision.task_id = task_id;
        auto it = std::find_if(records.begin(), records.end(),
                               [task_id](const HostTaskRecord& r) {
                                   return r.checkpoint.task_id == task_id;
                               });
        HostTaskRecord record;
        if (it != records.end()) record = *it;
        else {
            record.checkpoint.task_id = task_id;
            record.checkpoint.url = "https://example.invalid/mob007";
            record.checkpoint.output_path = "C:/downloads/mob007.bin";
            record.generation = 1;
        }
        const bool user_paused = is_user_paused(task_id);
        const bool system_owned = is_system_owned(task_id);
        bool changed = false;

        switch (event.state) {
            case AppLifecycleState::Foreground:
                if (policy_paused_.count(task_id) && !user_paused) {
                    record.checkpoint.status = TaskStatus::Pending;
                    record.user_paused = false;
                    record.run_requested = true;
                    ++record.revision;
                    policy_paused_.erase(task_id);
                    decision.action = LifecycleAction::Resume;
                    decision.reason_code = "policy_pause_resumed";
                    changed = true;
                } else {
                    decision.action = LifecycleAction::Skip;
                    decision.reason_code = user_paused ? "user_paused_kept_paused"
                                                       : "foreground_active";
                }
                break;
            case AppLifecycleState::Background:
                if (!config_.allow_background_transfer) {
                    if (user_paused) {
                        decision.action = LifecycleAction::Skip;
                        decision.reason_code = "user_paused_kept_paused";
                    } else {
                        record.checkpoint.status = TaskStatus::Paused;
                        record.user_paused = true;
                        record.run_requested = false;
                        ++record.revision;
                        policy_paused_.insert(task_id);
                        decision.action = LifecycleAction::PauseAndCheckpoint;
                        decision.reason_code = "background_policy_paused";
                        changed = true;
                    }
                } else {
                    ++record.revision;
                    decision.action = LifecycleAction::SaveCheckpoint;
                    decision.reason_code = "background_checkpoint_saved";
                    changed = true;
                }
                break;
            case AppLifecycleState::ExecutionBudgetExpired:
                if (system_owned && !user_paused) {
                    // System-owned transfer survives app budget expiry via OS handoff.
                    ++record.revision;
                    decision.action = LifecycleAction::SuspendForSystemOwnership;
                    decision.reason_code = "system_owned_handoff";
                    changed = true;
                } else if (!user_paused) {
                    record.checkpoint.status = TaskStatus::Paused;
                    record.user_paused = true;
                    record.run_requested = false;
                    ++record.revision;
                    policy_paused_.insert(task_id);
                    decision.action = LifecycleAction::PauseAndCheckpoint;
                    decision.reason_code = "execution_budget_checkpoint";
                    changed = true;
                } else {
                    decision.action = LifecycleAction::Skip;
                    decision.reason_code = "user_paused_kept_paused";
                }
                break;
            case AppLifecycleState::ProcessTerminated:
                if (system_owned && !user_paused) {
                    // Keep run_requested so MOB-003 rebind can restore the OS task.
                    ++record.revision;
                    decision.action = LifecycleAction::SaveCheckpoint;
                    decision.reason_code = "system_owned_termination_checkpoint";
                } else {
                    // Native in-process work must never auto-start after an
                    // unscheduled exit.
                    record.checkpoint.status = TaskStatus::Paused;
                    record.user_paused = true;
                    record.run_requested = false;
                    ++record.revision;
                    decision.action = LifecycleAction::PauseAndCheckpoint;
                    decision.reason_code = "unscheduled_exit_checkpoint";
                }
                changed = true;
                break;
        }
        if (changed) {
            mutated = true;
            if (!save_task(record)) {
                last_error_ = "checkpoint_save_failed";
                decisions.clear();
                return decisions;
            }
            if (it != records.end()) *it = std::move(record);
            else records.push_back(std::move(record));
        }
        decisions.push_back(std::move(decision));
    }
    if (mutated && !task_store_.flush_durable(last_error_)) {
        decisions.clear();
        return decisions;
    }
    return decisions;
}

std::vector<RestartRebindDecision> AppLifecycleController::rebind_after_restart(
    const ExternalTaskProbe& probe) {
    const auto link_decisions = link_store_.reconcile(probe);
    const auto recovery = HostTaskRecovery::recover(task_store_, true, true);
    std::vector<HostTaskRecord> records;
    std::string error;
    if (!task_store_.load(records, error)) {
        last_error_ = error;
        return {};
    }
    std::map<TaskId, HostTaskRecord> by_id;
    for (auto& record : records) by_id[record.checkpoint.task_id] = std::move(record);

    std::vector<RestartRebindDecision> results;
    for (const auto& link : link_store_.all()) {
        RestartRebindDecision decision;
        decision.task_id = link.task_id;
        decision.external_task_id = link.external_task_id;
        bool cleared_stale = false;
        for (const auto& rd : link_decisions) {
            if (rd.task_id == link.task_id &&
                rd.action == ReconcileDecision::Action::ClearStale) {
                cleared_stale = true;
            }
        }
        const auto task_it = by_id.find(link.task_id);
        const bool intent_active =
            task_it != by_id.end() && task_it->second.run_requested &&
            !task_it->second.user_paused &&
            task_it->second.checkpoint.status != TaskStatus::Completed &&
            task_it->second.checkpoint.status != TaskStatus::Cancelled;
        if (!is_system_owned(link.task_id) || cleared_stale ||
            link.state == ExternalLinkState::Completed ||
            link.state == ExternalLinkState::Cancelled ||
            link.state == ExternalLinkState::Orphaned) {
            decision.rebound = false;
            decision.reason_code = "terminal_or_unowned_link";
        } else if (!intent_active) {
            decision.rebound = false;
            decision.reason_code = "paused_or_cancelled_not_rebound";
        } else {
            decision.rebound = true;
            decision.reason_code = "system_owned_rebound";
        }
        (void)recovery;
        results.push_back(std::move(decision));
    }
    return results;
}

} // namespace falcon
