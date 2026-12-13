#include "daemon_lifecycle.hpp"

#include <utility>

namespace falcon::daemon {

DaemonLifecycle::DaemonLifecycle(DaemonShutdownHooks hooks)
    : hooks_(std::move(hooks)) {}

void DaemonLifecycle::shutdown() {
    std::call_once(shutdown_once_, [this]() {
        if (hooks_.clear_pull_source_provider) hooks_.clear_pull_source_provider();
        if (hooks_.clear_pull_segment_store) hooks_.clear_pull_segment_store();
        if (hooks_.stop_rpc_server) hooks_.stop_rpc_server();
        if (hooks_.stop_swarm_data_service) hooks_.stop_swarm_data_service();
        if (hooks_.drain_download_engine) hooks_.drain_download_engine();
        if (hooks_.stop_task_persistence) hooks_.stop_task_persistence();
    });
}

} // namespace falcon::daemon
