#pragma once

#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/pull/range_plan.hpp>
#include <falcon/types.hpp>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

namespace falcon {

/// Forward declarations
class DownloadTask;
class IEventListener;

/// Single segment download information
struct Segment {
    std::size_t index;              // Segment index
    Bytes start;                    // Start byte position (inclusive)
    Bytes end;                      // End byte position (inclusive)
    std::atomic<Bytes> downloaded{0};  // Bytes downloaded for this segment
    std::atomic<bool> completed{false};
    std::atomic<bool> active{false};

    Segment(std::size_t idx, Bytes s, Bytes e)
        : index(idx), start(s), end(e) {}

    /// Get segment size in bytes
    [[nodiscard]] Bytes size() const noexcept {
        if (end < start) {
            return 0;
        }
        return end - start + 1;
    }

    /// Get remaining bytes
    [[nodiscard]] Bytes remaining() const noexcept {
        Bytes seg_size = size();
        Bytes downloaded_bytes = downloaded.load();
        return downloaded_bytes >= seg_size ? 0 : seg_size - downloaded_bytes;
    }

    /// Get progress ratio (0.0 ~ 1.0)
    [[nodiscard]] float progress() const noexcept {
        Bytes seg_size = size();
        return seg_size > 0 ? static_cast<float>(downloaded.load()) / static_cast<float>(seg_size) : 1.0f;
    }
};

/// Statistics for segmented download
struct SegmentStats {
    std::atomic<Bytes> total_downloaded{0};
    std::atomic<Bytes> total_size{0};
    std::atomic<std::size_t> completed_segments{0};
    std::atomic<std::size_t> active_connections{0};
    std::chrono::steady_clock::time_point start_time;
    std::chrono::steady_clock::time_point last_update;
    Bytes last_downloaded{0};

    /// Get overall progress (0.0 ~ 1.0)
    [[nodiscard]] float progress() const noexcept {
        Bytes total = total_size.load();
        return total > 0 ? static_cast<float>(total_downloaded.load()) / static_cast<float>(total) : 0.0f;
    }

    /// Get download speed in bytes/second
    [[nodiscard]] BytesPerSecond speed() const noexcept {
        auto now = std::chrono::steady_clock::now();
        auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
            now - last_update).count();

        if (elapsed <= 0) {
            return 0;
        }

        Bytes downloaded = total_downloaded.load();
        Bytes diff = downloaded - last_downloaded;

        // Update last_update time
        // Note: This is called from read context, so we can't update here
        // The caller should update last_update after getting the speed

        return (diff * 1000) / static_cast<Bytes>(elapsed);
    }
};

/// Configuration for segmented downloader
struct SegmentConfig {
    /// Number of concurrent connections (0 = auto-detect based on file size)
    std::size_t num_connections = 4;

    /// Minimum segment size in bytes (files smaller than this won't be split)
    std::size_t min_segment_size = 1024 * 1024;  // 1 MB

    /// Maximum segment size in bytes (each segment won't exceed this)
    std::size_t max_segment_size = 16 * 1024 * 1024;  // 16 MB

    /// Minimum file size to enable segmented download (0 = always enabled)
    std::size_t min_file_size = 5 * 1024 * 1024;  // 5 MB

    /// Optional strong version key binding .seg checkpoint files (DLC-105b).
    std::string resume_version_key;
    bool require_existing_layout = false;

    /// Connection timeout per segment
    std::size_t timeout_seconds = 30;

    /// Maximum retry attempts per segment
    std::size_t max_retries = 3;

    /// Retry delay in milliseconds
    std::size_t retry_delay_ms = 1000;

    /// Buffer size for each segment download
    std::size_t buffer_size = 64 * 1024;  // 64 KB

    /// Enable adaptive segment sizing
    bool adaptive_sizing = true;

    /// Slow speed threshold in bytes/sec (0 = disabled)
    /// If speed stays below this for slow_timeout, restart the connection
    BytesPerSecond slow_speed_threshold = 1024;  // 1 KB/s

    /// Time in seconds to wait before restarting slow connection
    std::size_t slow_timeout = 30;
};

/// Segment downloader for multi-threaded chunked downloads
/**
 * This class implements aria2-style segmented downloading:
 * - Splits files into multiple segments
 * - Downloads segments in parallel using multiple connections
 * - Merges segments into final file
 * - Supports pause/resume per segment
 * - Adaptive connection allocation
 */
class SegmentDownloader {
public:
    using ProgressCallback = std::function<void(Bytes downloaded, Bytes total,
                                                BytesPerSecond speed)>;

    /// Callback function type for downloading a single segment
    ///
    /// live_progress：段内实时进度接收器（display/speed 专用）。实现方应在
    /// 传输过程中把「本次尝试的绝对段进度」（= 起始时已有段文件尺寸 +
    /// 本次已传字节）relaxed store 进去——SegmentDownloader 的监控线程按
    /// 1s tick 汇总该值计算任务级速度与进度。失败路径随后会以段文件
    /// 磁盘真相覆写该原子（best-effort read），Range 起点始终由磁盘推导，
    /// live store 只影响显示不影响续传语义；瞬时越界值由消费方
    /// min(downloaded, size) 钳制
    using SegmentDownloadFunc = std::function<bool(
        const std::string& url,
        Bytes start,
        Bytes end,
        const std::string& output_path,
        std::atomic<bool>& cancelled,
        std::atomic<Bytes>& live_progress
    )>;

    /// Create a segment downloader
    SegmentDownloader(DownloadTask::Ptr task,
                      const std::string& url,
                      const std::string& output_path,
                      const SegmentConfig& config = {},
                      const std::string& merge_output_path = {});

    /// Scheduler-only construction for protocol-owned transfer sessions.
    /// This form has no DownloadTask dependency; callers receive snapshots
    /// through the callback and own pause/cancel dispatch.
    SegmentDownloader(Bytes file_size, bool resume_enabled,
                      bool create_directory, const std::string& url,
                      const std::string& output_path,
                      const SegmentConfig& config,
                      ProgressCallback progress,
                      const std::string& merge_output_path = {});

    /// Destructor
    ~SegmentDownloader();

    // Non-copyable, non-movable
    SegmentDownloader(const SegmentDownloader&) = delete;
    SegmentDownloader& operator=(const SegmentDownloader&) = delete;
    SegmentDownloader(SegmentDownloader&&) = delete;
    SegmentDownloader& operator=(SegmentDownloader&&) = delete;

    /// Start segmented download
    /// @param download_func Function to download a single segment
    /// @return true if download completed successfully
    bool start(SegmentDownloadFunc download_func);

    /// Pause the download (stops all active segments)
    void pause();

    /// Resume the download (restarts from current progress)
    void resume();

    /// Cancel the download
    void cancel();

    /// Cancel the download but preserve segment breakpoint files
    /**
     * 暂停语义：在途段连接经 cancelled 原子中止（与 cancel 相同的
     * 唤醒与 join 收口），但段断点文件原样保留——下一次 start() 的
     * 恢复检测从断点续传（暂停→继续进度接着走）。析构按该标志跳过
     * 段文件清理；终局清理由任务取消/删除路径负责
     */
    void cancel_preserve_segments();

    /// 失败收口查询：start() 返回 false 时区分「段失败」（重试耗尽/
    /// 异常，failed_ 置位）与「用户停止」（pause/cancel——含 resume
    /// 抢跑竞态下旧实例的退出）。任务状态不可作为归类依据：resume
    /// 会并发把任务置回 Downloading，旧实例退出时按任务状态归类会
    /// 把正常停止误判为失败（B11「点继续后任务立即 Failed」根因）
    [[nodiscard]] bool was_failed() const noexcept {
        return failed_.load(std::memory_order_acquire);
    }

    /// 段断点保留标志查询：该标志仅在用户暂停路径
    /// （cancel_preserve_segments）置位——start() 返回 false 且
    /// was_failed() 为真时若本标志为真，说明本实例的失败退出发生
    /// 在暂停接管之后（旧 attempt 的迟到失败收口，任务归属已可能
    /// 转移给同 id 的新一轮 attempt）
    [[nodiscard]] bool cancel_preserved() const noexcept {
        return preserve_segments_.load(std::memory_order_acquire);
    }

    /// 失败消息查询：段失败收口时最后记账的原因（重试耗尽时置位），
    /// 供 handler 层拼进任务错误消息——替代常量文案让日志可定位；
    /// 无记账返回空串
    [[nodiscard]] std::string failure_message() const;

    /// Check if download is active
    [[nodiscard]] bool is_active() const noexcept;

    /// Get current progress (0.0 ~ 1.0)
    [[nodiscard]] float progress() const noexcept;

    /// Get download speed in bytes/second
    [[nodiscard]] BytesPerSecond speed() const noexcept;

    /// Get total downloaded bytes
    [[nodiscard]] Bytes downloaded_bytes() const noexcept;

    /// Get total file size
    [[nodiscard]] Bytes total_bytes() const noexcept;

    /// Get number of completed segments
    [[nodiscard]] std::size_t completed_segments() const noexcept;

    /// Get total number of segments
    [[nodiscard]] std::size_t total_segments() const noexcept;

    /// Get current number of active connections
    [[nodiscard]] std::size_t active_connections() const noexcept;

    /// Set event listener
    void set_event_listener(IEventListener* listener);

    /// Get segment configuration
    [[nodiscard]] const SegmentConfig& config() const noexcept {
        return config_;
    }

    /// Calculate optimal number of segments for a given file size
    [[nodiscard]] static std::size_t calculate_optimal_segments(
        Bytes file_size,
        const SegmentConfig& config = {});

private:
    /// Initialize segments based on file size
    void initialize_segments(Bytes file_size);

    /// Worker thread function for downloading a single segment
    void download_segment(std::shared_ptr<Segment> segment,
                          SegmentDownloadFunc download_func);

    /// Merge all completed segments into final file
    bool merge_segments();

    /// Allocate a segment to a worker thread
    std::shared_ptr<Segment> allocate_segment();

    /// Mark segment as completed and allocate next one
    void complete_segment(std::shared_ptr<Segment> segment);

    /// Update progress statistics
    void update_progress();

    /// Check if all segments are completed
    [[nodiscard]] bool all_segments_completed() const noexcept;

    /// Get temporary file path for a segment
    [[nodiscard]] std::string get_segment_path(std::size_t segment_index) const;

    /// Clean up temporary segment files
    void cleanup_segment_files();

    /// Monitor slow connections and restart them
    void monitor_connections();

    /// Calculate segment sizes adaptively
    [[nodiscard]] std::vector<Bytes> calculate_adaptive_segment_lengths(
        Bytes file_size);

private:
    struct FailureState {
        /// failure_message() 是 const 查询——读锁经 mutable 互斥量
        mutable std::mutex mutex;
        std::optional<std::string> message;
    };

    DownloadTask::Ptr task_;
    Bytes file_size_ = 0;
    bool resume_enabled_ = false;
    bool create_directory_ = false;
    ProgressCallback progress_callback_;
    std::string url_;
    std::string output_path_;
    std::string merge_output_path_;
    SegmentConfig config_;

    std::unique_ptr<protocols::RangePlan> range_plan_;
    std::vector<std::shared_ptr<Segment>> segments_;
    std::vector<std::thread> workers_;
    std::thread monitor_thread_;

    SegmentStats stats_;

    std::atomic<bool> running_{false};
    std::atomic<bool> paused_{false};
    std::atomic<bool> cancelled_{false};
    /// 暂停保留断点标志：置位后析构跳过段文件清理（段断点留待
    /// resume 续传；任务取消/删除时由 handler 终局清扫）
    std::atomic<bool> preserve_segments_{false};

    std::mutex segments_mutex_;
    std::mutex workers_mutex_;
    std::condition_variable cv_;

    std::size_t next_segment_{0};
    std::atomic<std::size_t> active_workers_{0};
    std::atomic<bool> failed_{false};
    FailureState failure_;

    IEventListener* event_listener_{nullptr};

    std::atomic<BytesPerSecond> current_speed_{0};
};

}  // namespace falcon
