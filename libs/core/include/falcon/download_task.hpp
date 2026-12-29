#pragma once

#include <falcon/download_options.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/types.hpp>
#include <falcon/task_state_machine.hpp>
#include <falcon/task_metrics.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

namespace falcon {

class OutputReservation;

// Forward declarations
class IProtocolHandler;
class TransferWriteBarrier;

/// Owned, point-in-time value returned to callers that need to observe a task
/// without retaining a mutable DownloadTask object.
struct TaskSnapshot {
    TaskKey key;
    TaskGeneration generation = 0;
    std::uint64_t revision = 0;
    std::string url;
    TaskStatus status = TaskStatus::Pending;
    TaskPriority priority = TaskPriority::Normal;
    Bytes downloaded_bytes = 0;
    Bytes total_bytes = 0;
    BytesPerSecond speed = 0;
    float progress = 0.0f;
    std::string output_path;
    std::string error_message;
    std::int64_t completed_at_epoch = 0;
    SeedInfo seed_info;
    PeerCounts peer_counts;
    std::optional<VerificationInfo> verification;
};

/// Called in task mutation order. Only enqueue the owned value here. The
/// callback must not re-enter the engine, perform I/O, or wait for a consumer.
class ITaskCheckpointSink {
public:
    virtual ~ITaskCheckpointSink() = default;
    virtual void enqueue(TaskSnapshot snapshot, bool progress_only) noexcept = 0;
};

/// Download task class representing a single download operation
class DownloadTask : public std::enable_shared_from_this<DownloadTask> {
public:
    using Ptr = std::shared_ptr<DownloadTask>;
    using WeakPtr = std::weak_ptr<DownloadTask>;

    /// Create a new download task
    /// @param id Unique task identifier
    /// @param url Download URL
    /// @param options Download options
    DownloadTask(TaskId id, std::string url, DownloadOptions options);

    /// Destructor
    ~DownloadTask();

    // Non-copyable
    DownloadTask(const DownloadTask&) = delete;
    DownloadTask& operator=(const DownloadTask&) = delete;

    // Non-movable (due to atomic members)
    DownloadTask(DownloadTask&&) = delete;
    DownloadTask& operator=(DownloadTask&&) = delete;

    // === Status Query ===

    /// Get task ID
    [[nodiscard]] TaskId id() const noexcept { return id_; }

    /// Get download URL
    [[nodiscard]] const std::string& url() const noexcept { return url_; }

    /// Get current status
    [[nodiscard]] TaskStatus status() const noexcept { return status_.load(); }

    /// 完成时刻（epoch 秒；0 = 未完成/旧记录无值）。set_status 转入
    /// Completed 时盖章，重复转入不覆盖（首次盖章为准）。
    /// daemon 侧持久化走 storage 的 completed_at，不消费此内存字段。
    [[nodiscard]] std::int64_t completed_at_epoch() const noexcept {
        return completed_at_epoch_.load();
    }

    /// Get download progress (0.0 ~ 1.0)
    [[nodiscard]] float progress() const noexcept;

    /// Get total file size in bytes (0 if unknown)
    [[nodiscard]] Bytes total_bytes() const noexcept {
        return total_bytes_.load();
    }

    /// Get downloaded bytes
    [[nodiscard]] Bytes downloaded_bytes() const noexcept {
        return downloaded_bytes_.load();
    }

    /// Get current download speed in bytes/second
    [[nodiscard]] BytesPerSecond speed() const noexcept {
        return current_speed_.load();
    }

    /// Get output file path
    [[nodiscard]] const std::string& output_path() const noexcept {
        return output_path_;
    }

    /// The lifetime guard for this task's final path and resumable temp file.
    [[nodiscard]] std::shared_ptr<OutputReservation> output_reservation() const noexcept {
        return std::atomic_load(&output_reservation_);
    }
    void set_output_reservation(std::shared_ptr<OutputReservation> reservation) {
        std::atomic_store(&output_reservation_, std::move(reservation));
    }

    /// Get download options
    [[nodiscard]] const DownloadOptions& options() const noexcept {
        return options_;
    }

    /// Get file info (available after preparation)
    [[nodiscard]] const FileInfo& file_info() const noexcept {
        return file_info_;
    }

    /// Get error message (if failed)
    [[nodiscard]] const std::string& error_message() const noexcept {
        return error_message_;
    }

    /// Get start time
    [[nodiscard]] TimePoint start_time() const noexcept { return start_time_; }

    /// Get elapsed time
    [[nodiscard]] Duration elapsed() const noexcept;

    /// Get estimated remaining time
    [[nodiscard]] Duration estimated_remaining() const noexcept;

    /// Get seeding snapshot (BitTorrent only; all-zero before seeding starts)
    [[nodiscard]] SeedInfo get_seed_info() const;

    /// Get protocol-layer node counts (todo UI-DL-004; 多源协议有值，
    /// 单源协议 unset——调用方以 nullopt 区分「缺失」与 0)
    [[nodiscard]] PeerCounts get_peer_counts() const;

    /// Publish protocol-layer node counts (BT 插件监控线程每 tick 调用)
    void update_peer_counts(const PeerCounts& counts);

    /// Get file verification result (todo UI-DL-005; 协议层发布后非空，
    /// 无校验源协议 unset——调用方以 nullopt 渲染空值)
    [[nodiscard]] std::optional<VerificationInfo> get_verification() const;

    /// Publish file verification result (协议层校验完成后调用一次)
    void update_verification(const VerificationInfo& info);
    /// Clear stale verification before an attempt without an expected digest.
    void clear_verification();

    /// Check if task is active (downloading or preparing)
    [[nodiscard]] bool is_active() const noexcept;

    /// Check if task is finished (completed, failed, or cancelled)
    [[nodiscard]] bool is_finished() const noexcept;
    [[nodiscard]] bool cancellation_requested() const noexcept { return cancel_requested_.load(); }
    [[nodiscard]] bool pause_requested() const noexcept { return pause_requested_.load(); }
    void request_pause() noexcept;
    /// Atomically performs still-pause-requested and generation unchanged -> set Paused (DLC-104i guard against old generation overwriting new Pending)
    bool apply_pause_if_requested(TaskGeneration generation);
    /// Atomically performs Paused -> Pending and clears pause_requested (DLC-104i fast resume)
    bool prepare_restart_from_pause();
    void request_cancel() noexcept { cancel_requested_.store(true); }

    /// Get task priority
    [[nodiscard]] TaskPriority get_priority() const noexcept { return priority_.load(); }

    /// Set task priority
    void set_priority(TaskPriority priority);

    // === Control Operations ===

    /// Pause the download
    /// @return true if paused successfully
    bool pause();

    /// Resume a paused download
    /// @return true if resumed successfully
    bool resume();

    /// Cancel the download
    /// @return true if cancelled successfully
    bool cancel();

    /// Request that seeding stop (BitTorrent). 粘性标志：跨 pause/resume
    /// 存活，直到任务移除；BT 监控循环与策略达标走同一收口路径。
    void request_stop_seeding() noexcept;

    /// Whether stop-seeding was requested
    [[nodiscard]] bool stop_seeding_requested() const noexcept {
        return stop_seeding_requested_.load();
    }

    /// Wait for task to complete
    void wait();

    /// Wait for task with timeout
    /// @param timeout Maximum time to wait
    /// @return true if task completed, false if timeout
    bool wait_for(Duration timeout);

    // === Internal Methods (used by engine) ===

    /// Set the protocol handler
    void set_handler(std::shared_ptr<IProtocolHandler> handler);

    /// Get the protocol handler
    std::shared_ptr<IProtocolHandler> get_handler() const;

    /// Set event listener
    void set_listener(IEventListener* listener);
    void set_scoped_listener(std::shared_ptr<IEventListener> listener);

    /// Bind before publishing a new task to its host.
    void bind_checkpoint_sink(const std::shared_ptr<ITaskCheckpointSink>& sink,
                              const NodeId& node);
    /// Only valid on a newly reconstructed, unstarted task.
    bool restore_checkpoint(const TaskSnapshot& snapshot);

    /// Update task status (internal)
    void set_status(TaskStatus new_status);

    /// Start a new execution attempt and return its generation token.
    [[nodiscard]] TaskGeneration begin_attempt();
    /// Atomically claim a queued task. A concurrent pause/cancel owns the
    /// transition if it got to the task first.
    bool begin_scheduled_attempt(TaskGeneration& generation);
    [[nodiscard]] TaskGeneration generation() const;

    /// Generation-aware callback entry points. Stale attempts return false.
    bool set_status(TaskGeneration generation, TaskStatus new_status);
    bool update_progress(TaskGeneration generation, Bytes downloaded, Bytes total,
                         BytesPerSecond speed);
    bool set_error(TaskGeneration generation, const std::string& message);
    bool set_output_path(TaskGeneration generation, const std::string& path);
    bool set_write_barrier(TaskGeneration generation,
                           std::shared_ptr<TransferWriteBarrier> barrier);
    void clear_write_barrier(TaskGeneration generation);

    /// Update progress (internal)
    void update_progress(Bytes downloaded, Bytes total, BytesPerSecond speed);

    /// Publish seeding snapshot (internal; called by BT plugin monitor loop)
    void update_seed_info(const SeedInfo& info);

    /// Set file info (internal)
    void set_file_info(const FileInfo& info);

    /// Set output path (internal)
    void set_output_path(const std::string& path);

    /// Set error message (internal)
    void set_error(const std::string& message);

    /// Mark as started (internal)
    void mark_started();

    /// Get progress info structure
    [[nodiscard]] ProgressInfo get_progress_info() const;

    /// Copy a point-in-time task view using the owning node identity.
    [[nodiscard]] TaskSnapshot snapshot(const NodeId& node_id) const;

private:
    TaskSnapshot snapshot_locked(const NodeId& node) const;
    void checkpoint_locked(bool progress_only = false) const;
    std::weak_ptr<ITaskCheckpointSink> checkpoint_sink_;
    NodeId checkpoint_node_;
    TaskId id_;
    std::string url_;
    DownloadOptions options_;

    std::atomic<TaskStatus> status_{TaskStatus::Pending};
    /// 完成时刻（epoch 秒；0 = 未完成）。set_status 首次转入 Completed 时盖章
    std::atomic<std::int64_t> completed_at_epoch_{0};
    std::atomic<Bytes> total_bytes_{0};
    std::atomic<Bytes> downloaded_bytes_{0};
    std::atomic<BytesPerSecond> current_speed_{0};
    std::atomic<TaskPriority> priority_{TaskPriority::Normal};
    bool between_attempts_ = false;
    bool restored_ = false;
    TaskGeneration generation_ = 0; // guarded by mutex_
    std::uint64_t revision_ = 0;    // guarded by mutex_

    std::string output_path_;
    std::shared_ptr<OutputReservation> output_reservation_;
    std::string error_message_;
    FileInfo file_info_;

    TimePoint start_time_;
    TimePoint last_progress_time_;
    /// 上次 on_progress 实际下发时刻：progress_interval_ms 节流基准
    /// （epoch 起，首次更新必然超过任一合理间隔而直接放行）
    TimePoint last_on_progress_{};

    std::shared_ptr<IProtocolHandler> handler_;
    std::shared_ptr<TransferWriteBarrier> write_barrier_;
    std::shared_ptr<IEventListener> listener_;

    mutable std::mutex mutex_;
    std::condition_variable cv_;
    std::atomic<bool> cancel_requested_{false};
    std::atomic<bool> pause_requested_{false};
    std::atomic<bool> stop_seeding_requested_{false};

    /// 做种快照：BT 插件监控线程发布、UI/RPC 线程读取，mutex_ 守护
    SeedInfo seed_info_;

    /// 节点计数快照：同 seed_info_ 发布/读取路径（todo UI-DL-004）
    PeerCounts peer_counts_;

    /// 文件校验结果：同 seed_info_ 发布/读取路径（todo UI-DL-005）
    std::optional<VerificationInfo> verification_;
};

}  // namespace falcon
