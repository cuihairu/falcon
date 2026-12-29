/**
 * @file app_lifecycle_policy.hpp
 * @brief MOB-007 application lifecycle and background execution policy
 *
 * Combines MOB-002 execution backends, MOB-003 external task links and MOB-005
 * host persistence. Simulates foreground/background transitions, execution
 * budget expiry and unscheduled process exit: recoverable tasks persist a
 * monotonic checkpoint, policy-induced pauses are distinguishable from user
 * pauses, and system-owned transfers are re-associated on restart without
 * reviving cancelled or user-paused work.
 */
#pragma once

#include <falcon/external_task_link.hpp>
#include <falcon/host_task_store.hpp>

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon {

enum class AppLifecycleState : std::uint8_t {
    Foreground,
    Background,
    ExecutionBudgetExpired,
    ProcessTerminated,
};

enum class LifecycleAction : std::uint8_t {
    Continue,
    SaveCheckpoint,
    PauseAndCheckpoint,
    Resume,
    SuspendForSystemOwnership,
    Skip,
};

struct LifecycleEvent {
    AppLifecycleState state = AppLifecycleState::Foreground;
    std::uint64_t now_ms = 0;
    std::uint64_t remaining_budget_ms = 0;
    bool unscheduled_exit = false;
};

struct LifecyclePolicyConfig {
    bool allow_background_transfer = false;
    std::uint64_t checkpoint_interval_ms = 1000;
    std::uint64_t budget_checkpoint_threshold_ms = 5000;
};

struct LifecycleDecision {
    TaskId task_id = INVALID_TASK_ID;
    LifecycleAction action = LifecycleAction::Continue;
    std::string reason_code;
};

struct RestartRebindDecision {
    TaskId task_id = INVALID_TASK_ID;
    bool rebound = false;
    std::string external_task_id;
    std::string reason_code;
};

class AppLifecycleController {
public:
    AppLifecycleController(
        IHostTaskStore& task_store, ExternalTaskLinkStore& link_store,
        LifecyclePolicyConfig config = {});

    void mark_user_paused(TaskId task_id);
    void mark_user_resumed(TaskId task_id);
    [[nodiscard]] bool is_user_paused(TaskId task_id) const;

    /// Persist checkpoint bytes for an active task with monotonic revision.
    bool update_checkpoint(TaskId task_id, std::uint64_t bytes_downloaded,
                           TaskGeneration generation, std::string& error);

    std::vector<LifecycleDecision> on_event(
        const LifecycleEvent& event, const std::vector<TaskId>& active_tasks);

    std::vector<RestartRebindDecision> rebind_after_restart(
        const ExternalTaskProbe& probe);

    [[nodiscard]] const std::string& last_error() const noexcept {
        return last_error_;
    }

private:
    [[nodiscard]] bool is_system_owned(TaskId task_id) const;
    [[nodiscard]] bool save_task(const HostTaskRecord& record);

    IHostTaskStore& task_store_;
    ExternalTaskLinkStore& link_store_;
    LifecyclePolicyConfig config_;
    std::set<TaskId> user_paused_;
    std::set<TaskId> policy_paused_;
    std::string last_error_;
};

const char* app_lifecycle_state_name(AppLifecycleState state) noexcept;
const char* lifecycle_action_name(LifecycleAction action) noexcept;

} // namespace falcon
