#pragma once

#include <functional>
#include <mutex>

namespace falcon::daemon {

/// Ordered shutdown hooks for daemon-owned services.
struct DaemonShutdownHooks {
    std::function<void()> clear_pull_source_provider;
    std::function<void()> clear_pull_segment_store;
    std::function<void()> stop_rpc_server;
    std::function<void()> stop_swarm_data_service;
    std::function<void()> drain_download_engine;
    std::function<void()> stop_task_persistence;
};

/// Executes shutdown once in dependency order, including concurrent requests.
class DaemonLifecycle final {
public:
    explicit DaemonLifecycle(DaemonShutdownHooks hooks);
    void shutdown();

private:
    DaemonShutdownHooks hooks_;
    std::once_flag shutdown_once_;
};

} // namespace falcon::daemon
