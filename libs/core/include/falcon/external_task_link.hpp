/**
 * @file external_task_link.hpp
 * @brief MOB-003 durable association between Falcon tasks and external tasks
 *
 * Records the execution backend, local session id, external/OS task id,
 * execution generation and the user's intent before and after submission.
 * A pending-bind record is persisted BEFORE submitting to an external backend
 * so a process exit before write-back can be reconciled on restart without
 * issuing a duplicate download or reviving a cancelled/paused user intent.
 */
#pragma once

#include <falcon/execution_backend.hpp>
#include <falcon/types.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <vector>

namespace falcon {

enum class ExternalLinkUserIntent : std::uint8_t {
    Run,
    Paused,
    Cancelled,
};

enum class ExternalLinkState : std::uint8_t {
    PendingBind,
    Bound,
    Completed,
    Cancelled,
    Orphaned,
};

struct ExternalTaskLink {
    TaskId task_id = INVALID_TASK_ID;
    ExecutionBackendKind backend = ExecutionBackendKind::NativeEngine;
    SystemAgentMode agent_mode = SystemAgentMode::None;
    std::string backend_session_id;
    std::string external_task_id;
    TaskGeneration generation = 0;
    ExternalLinkUserIntent user_intent = ExternalLinkUserIntent::Run;
    ExternalLinkState state = ExternalLinkState::PendingBind;
    std::uint64_t revision = 0;
    std::uint64_t observed_bytes = 0;
};

struct ExternalTaskObservation {
    bool exists = false;
    bool completed = false;
    std::uint64_t bytes = 0;
};

using ExternalTaskProbe =
    std::function<ExternalTaskObservation(const ExternalTaskLink&)>;

struct ReconcileDecision {
    enum class Action : std::uint8_t {
        Keep,
        RebindPending,
        AdoptExternalCompletion,
        ClearStale,
        PreserveNewState,
    };
    Action action = Action::Keep;
    TaskId task_id = INVALID_TASK_ID;
    std::string reason_code;
};

class ExternalTaskLinkStore {
public:
    explicit ExternalTaskLinkStore(std::filesystem::path journal_path);

    bool record_pending_bind(TaskId task_id, ExecutionBackendKind backend,
                             SystemAgentMode agent_mode,
                             const std::string& backend_session_id,
                             TaskGeneration generation,
                             ExternalLinkUserIntent user_intent);
    bool bind_external_id(TaskId task_id, const std::string& external_task_id,
                          TaskGeneration generation);
    bool update_user_intent(TaskId task_id, ExternalLinkUserIntent intent,
                            TaskGeneration generation);
    bool observe_external_completion(TaskId task_id,
                                     const std::string& external_task_id,
                                     TaskGeneration generation,
                                     std::uint64_t bytes);

    std::vector<ReconcileDecision> reconcile(const ExternalTaskProbe& probe);

    [[nodiscard]] bool has(TaskId task_id) const;
    [[nodiscard]] bool get(TaskId task_id, ExternalTaskLink& out) const;
    [[nodiscard]] std::vector<ExternalTaskLink> all() const;
    [[nodiscard]] std::size_t torn_tail_bytes() const noexcept {
        return torn_tail_bytes_;
    }
    [[nodiscard]] const std::string& last_error() const noexcept {
        return last_error_;
    }

private:
    bool persist(const ExternalTaskLink& link);
    void load();
    bool is_newer(TaskId task_id, TaskGeneration generation,
                  std::uint64_t revision) const;

    std::filesystem::path journal_path_;
    std::map<TaskId, ExternalTaskLink> links_;
    std::size_t torn_tail_bytes_ = 0;
    std::string last_error_;
};

const char* external_link_state_name(ExternalLinkState state) noexcept;
const char* external_link_intent_name(ExternalLinkUserIntent intent) noexcept;

} // namespace falcon
