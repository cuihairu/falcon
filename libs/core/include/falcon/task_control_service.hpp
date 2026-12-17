#pragma once

#include <falcon/types.hpp>

namespace falcon {

class DownloadEngine;

enum class TaskControlResult { Applied, NotFound, Rejected, Unsupported };

/// Shared in-process command entry used by desktop and daemon adapters.
class TaskControlService {
public:
    explicit TaskControlService(DownloadEngine& engine) noexcept;
    TaskControlResult execute(TaskId id, TaskCommandKind command);

private:
    DownloadEngine& engine_;
};

} // namespace falcon
