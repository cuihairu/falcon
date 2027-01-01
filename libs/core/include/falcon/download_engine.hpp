#pragma once

#include <falcon/capability_query.hpp>
#include <falcon/download_options.hpp>
#include <falcon/source_refresh.hpp>
#include <falcon/download_task.hpp>
#include <falcon/event_dispatcher.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/protocol_handler.hpp>
#include <falcon/transfer_protocol.hpp>
#include <falcon/types.hpp>

#include <chrono>
#include <cstddef>
#include <optional>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace falcon {

// Forward declarations
class TaskManager;
class ProtocolRegistry;
class EventDispatcher;

/// Per-input result for add_tasks_detailed. No URL or credentials are echoed.
enum class BatchAddStatus {
    Created, Duplicate, InvalidUrl, UnsupportedProtocol, CapabilityDenied, FileError, Failed,
};

struct BatchAddResult {
    std::size_t index;  ///< zero-based input position
    BatchAddStatus status;
    std::optional<TaskId> task_id;  ///< only populated for Created
    std::optional<std::size_t> duplicate_of;  ///< first matching input position
};

/// Main download engine class
class DownloadEngine {
public:
    /// Create a download engine with default configuration
    DownloadEngine();

    /// Create a download engine with custom configuration
    explicit DownloadEngine(const EngineConfig& config);

    /// Destructor
    ~DownloadEngine();

    // Non-copyable, non-movable
    DownloadEngine(const DownloadEngine&) = delete;
    DownloadEngine& operator=(const DownloadEngine&) = delete;
    DownloadEngine(DownloadEngine&&) = delete;
    DownloadEngine& operator=(DownloadEngine&&) = delete;

    // === Task Management ===

    /// Add a new download task
    /// @param url Download URL
    /// @param options Download options (optional)
    /// @return Task pointer, or nullptr if URL is not supported
    [[nodiscard]] DownloadTask::Ptr add_task(const std::string& url,
                                              const DownloadOptions& options = {});

    /// Add a task under a specific id (restart recovery: RPC addresses
    /// tasks by the id persisted from a previous run, so a restored task
    /// must re-enter the engine under that same id). The id counter is
    /// advanced past id so later automatic allocation never collides.
    /// @param id Requested task id; must not already be in use
    /// @return Task pointer, or nullptr if the id is already taken
    [[nodiscard]] DownloadTask::Ptr add_task_as_id(
        TaskId id, const std::string& url,
        const DownloadOptions& options = {});

    /// Add multiple download tasks
    /// @param urls List of URLs
    /// @param options Common download options
    /// @return List of task pointers
    [[nodiscard]] std::vector<DownloadTask::Ptr> add_tasks(
        const std::vector<std::string>& urls,
        const DownloadOptions& options = {});

    /// One result per input in order. Identical non-empty URLs within this batch
    /// refer to the first occurrence, even if it failed. No URL normalization.
    /// Unlike add_tasks(), this API reports skipped entries and deduplicates.
    [[nodiscard]] std::vector<BatchAddResult> add_tasks_detailed(
        const std::vector<std::string>& urls,
        const DownloadOptions& options = {});

    /// Get task by ID
    /// @param id Task ID
    /// @return Task pointer, or nullptr if not found
    [[nodiscard]] DownloadTask::Ptr get_task(TaskId id) const;

    /// Get an owned point-in-time snapshot; its key includes the owning node.
    [[nodiscard]] std::optional<TaskSnapshot> get_task_snapshot(TaskId id) const;

    /// Get point-in-time snapshots of tasks currently retained by the engine.
    [[nodiscard]] std::vector<TaskSnapshot> get_task_snapshots() const;

    /// Stable owner ID used by this engine's task keys.
    [[nodiscard]] const NodeId& node_id() const noexcept;

    /// Get all tasks
    [[nodiscard]] std::vector<DownloadTask::Ptr> get_all_tasks() const;

    /// Get tasks by status
    [[nodiscard]] std::vector<DownloadTask::Ptr> get_tasks_by_status(
        TaskStatus status) const;

    /// Get active tasks (downloading or preparing)
    [[nodiscard]] std::vector<DownloadTask::Ptr> get_active_tasks() const;

    /// Remove a completed/failed/cancelled task
    /// @param id Task ID
    /// @return true if removed successfully
    bool remove_task(TaskId id);

    /// Discard a newly added Pending task before it has been queued for work.
    /// Unlike cancel_task(), this emits no terminal status event.
    bool discard_unstarted_task(TaskId id);

    /// Remove all finished tasks
    /// @return Number of tasks removed
    std::size_t remove_finished_tasks();

    /// Set the auto-cleanup period for finished tasks (see
    /// TaskManager::set_cleanup_interval). Hosts that keep finished
    /// tasks visible until explicit user action pass a very large value.
    void set_cleanup_interval(std::chrono::seconds interval);

    // === Task Control ===

    /// Start a pending task
    /// @param id Task ID
    /// @return true if started successfully
    bool start_task(TaskId id);

    /// Pause a downloading task
    /// @param id Task ID
    /// @return true if paused successfully
    bool pause_task(TaskId id);

    /// Resume a paused task
    /// @param id Task ID
    /// @return true if resumed successfully
    bool resume_task(TaskId id);

    /// Validate and resume a stopped HTTP task using a fresh signed URL.
    /// The metadata probe may block. Call on the host's worker thread.
    /// A different resource requires a trusted matching SHA-256 from the host.
    /// After Queued, reacquire the task by ID. Earlier handles remain snapshots
    /// of the stopped attempt and cannot update the replacement.
    [[nodiscard]] RefreshStatus refresh_task_url(
        TaskId id, const std::string& replacement_url, const std::string& confirmed_sha256 = {});

    /// Cancel a task
    /// @param id Task ID
    /// @return true if cancelled successfully
    bool cancel_task(TaskId id);

    /// Pause all active tasks
    void pause_all();

    /// Stop accepting scheduled work, pause outstanding tasks and wait for
    /// actual session exits. On timeout return the task IDs still unwinding.
    [[nodiscard]] std::vector<TaskId> drain_for_shutdown(std::chrono::milliseconds timeout);

    /// Resume all paused tasks
    void resume_all();

    /// Cancel all tasks
    void cancel_all();

    /// Wait for all tasks to complete
    void wait_all();

    // === Plugin Management ===

    /// Register a protocol handler
    /// @param handler Protocol handler instance
    void register_handler(std::unique_ptr<IProtocolHandler> handler);

    /// Register a session-native protocol implementation.
    void register_protocol(std::unique_ptr<ITransferProtocol> protocol);

    /// Register a protocol handler factory
    /// @param factory Factory function
    void register_handler_factory(ProtocolHandlerFactory factory);

    /// Register built-in protocol handlers via an explicit loader function
    /// (e.g., falcon::register_builtin_protocol_handlers from libfalcon-protocols)
    /// and wire protocol registry extensions.
    void register_builtin_handlers(void (*loader)(ProtocolRegistry&));

    /// Get list of supported protocols
    [[nodiscard]] std::vector<std::string> get_supported_protocols() const;

    /// Check if a URL is supported
    [[nodiscard]] bool is_url_supported(const std::string& url) const;

    /// Install a layered capability authority consulted by every task admission
    /// entry point and by query_capability(). nullptr removes the policy.
    void set_capability_policy(std::shared_ptr<const CapabilityPolicy> policy);
    [[nodiscard]] std::shared_ptr<const CapabilityPolicy> capability_policy() const;

    /// Query a capability through build / instance-policy / task-authorization
    /// layers, returning the first denying layer and its reason.
    [[nodiscard]] CapabilityDecision query_capability(
        const CapabilityRequest& request,
        const std::set<std::string>& task_grants = {}) const;

    // === Event Handling ===

    /// Add an event listener
    /// @param listener Listener pointer (engine does not take ownership)
    void add_listener(IEventListener* listener);

    /// Remove an event listener
    /// @param listener Listener pointer
    void remove_listener(IEventListener* listener);

    /// MOB-009: route listener callbacks through the host's own thread/queue
    /// instead of the internal event dispatcher worker. nullptr restores the
    /// default behavior. The executor must preserve submission order; call
    /// drain_event_callbacks() before destroying the host's executor thread.
    void set_event_callback_executor(EventCallbackExecutor executor);

    /// MOB-009: wait until all callbacks already posted to the host executor
    /// have completed (safe to call before tearing down the host thread).
    void drain_event_callbacks();

    // === Configuration ===

    /// Get current configuration
    [[nodiscard]] const EngineConfig& config() const noexcept;

    /// Update this instance's log level without changing the process-wide
    /// logger (SDK-011 multi-instance isolation).
    void set_log_level(int level);

    /// Set global speed limit
    /// @param bytes_per_second Speed limit (0 = unlimited)
    void set_global_speed_limit(BytesPerSecond bytes_per_second);

    /// Get global speed limit
    /// @return Speed limit in bytes/second (0 = unlimited)
    [[nodiscard]] BytesPerSecond get_global_speed_limit() const;

    /// Set global upload speed limit in bytes/second (0 = unlimited).
    void set_global_upload_speed_limit(BytesPerSecond bytes_per_second);

    /// Get global upload speed limit in bytes/second.
    [[nodiscard]] BytesPerSecond get_global_upload_speed_limit() const;

    /// Set maximum concurrent tasks
    /// @param max_tasks Maximum number
    void set_max_concurrent_tasks(std::size_t max_tasks);

    /// Per-engine source provider and shard bitmap store injection (SDK seam).
    /// Replace the per-engine transfer output factory (DLC-106d).
    void set_output_factory(DownloadOutputFactory factory);
    void set_pull_source_provider(
        std::function<std::vector<std::string>(const std::string&)> provider);
    void set_segment_bitmap_store(SegmentBitmapStore store);

    /// Get maximum concurrent tasks
    /// @return Maximum number of concurrent tasks
    [[nodiscard]] std::size_t get_max_concurrent_tasks() const;

    /// Adjust task priority
    /// @param id Task ID
    /// @param priority New priority level
    /// @return true if priority was adjusted successfully
    bool adjust_task_priority(TaskId id, TaskPriority priority);

    // === Statistics ===

    /// Get total download speed
    [[nodiscard]] BytesPerSecond get_total_speed() const;

    /// Get number of active tasks
    [[nodiscard]] std::size_t get_active_task_count() const;

    /// Get total number of tasks
    [[nodiscard]] std::size_t get_total_task_count() const;

    // === Task ID Generation ===

    /// Advance the internal task-id counter so new tasks get ids above
    /// last_id. Never moves the counter backwards. Call on daemon startup
    /// to avoid id collisions with task records persisted by a previous run.
    /// @param last_id Highest task id already in use
    void set_next_task_id(TaskId last_id);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace falcon
