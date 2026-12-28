#pragma once
#include <falcon/task_files/task_file_service.hpp>

namespace falcon::daemon {
class TaskStorage;

namespace application {
TaskFileRepository make_file_repository(DownloadEngine& engine, TaskStorage* storage);
}
} // namespace falcon::daemon
