#include <falcon/task_control_service.hpp>

#include <falcon/download_engine.hpp>

namespace falcon {

TaskControlService::TaskControlService(DownloadEngine& engine) noexcept
    : engine_(engine) {}

TaskControlResult TaskControlService::execute(TaskId id,
                                              TaskCommandKind command) {
    const auto task = engine_.get_task(id);
    if (!task) return TaskControlResult::NotFound;

    switch (command) {
        case TaskCommandKind::Pause:
            if (task->status() == TaskStatus::Paused || task->is_finished()) {
                return TaskControlResult::Rejected;
            }
            return engine_.pause_task(id) ? TaskControlResult::Applied
                                          : TaskControlResult::Rejected;
        case TaskCommandKind::Resume:
            if (task->status() != TaskStatus::Paused) {
                return TaskControlResult::Rejected;
            }
            return engine_.resume_task(id) ? TaskControlResult::Applied
                                           : TaskControlResult::Rejected;
        case TaskCommandKind::Cancel:
            if (task->is_finished()) return TaskControlResult::Rejected;
            return engine_.cancel_task(id) ? TaskControlResult::Applied
                                           : TaskControlResult::Rejected;
        default:
            return TaskControlResult::Unsupported;
    }
}

} // namespace falcon
