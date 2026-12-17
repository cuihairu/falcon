#pragma once

#include <falcon/event_listener.hpp>

namespace falcon {

/// Canonical task-state rules shared by the task model and its callers.
class TaskStateMachine final {
public:
    [[nodiscard]] static constexpr bool is_terminal(TaskStatus status) noexcept {
        return status == TaskStatus::Completed || status == TaskStatus::Failed ||
               status == TaskStatus::Cancelled;
    }

    [[nodiscard]] static constexpr bool can_transition(TaskStatus from,
                                                        TaskStatus to) noexcept {
        if (from == to) return false;
        switch (from) {
            case TaskStatus::Pending:
                // Direct completion/failure/cancellation supports protocols
                // that finish during preparation and restore/test fixtures.
                return to != TaskStatus::Pending;
            case TaskStatus::Preparing:
                return to == TaskStatus::Downloading || to == TaskStatus::Paused ||
                       to == TaskStatus::Completed || to == TaskStatus::Failed ||
                       to == TaskStatus::Cancelled;
            case TaskStatus::Downloading:
                return to == TaskStatus::Paused || to == TaskStatus::Completed ||
                       to == TaskStatus::Failed || to == TaskStatus::Cancelled;
            case TaskStatus::Paused:
                return to == TaskStatus::Pending || to == TaskStatus::Preparing ||
                       to == TaskStatus::Downloading || to == TaskStatus::Completed ||
                       to == TaskStatus::Failed || to == TaskStatus::Cancelled;
            case TaskStatus::Completed:
            case TaskStatus::Cancelled:
                return false;
            case TaskStatus::Failed:
                return to == TaskStatus::Pending;
        }
        return false;
    }
};

} // namespace falcon
