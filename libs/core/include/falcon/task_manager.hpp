/**
 * @file task_manager.hpp
 * @brief 任务管理器接口
 * @author Falcon Team
 * @date 2025-12-21
 */

#pragma once

// Windows macro protection
#ifdef _WIN32
    #ifndef NOMINMAX
    #define NOMINMAX
    #endif
    #ifdef min
    #undef min
    #endif
    #ifdef max
    #undef max
    #endif
#endif

#include <falcon/download_output.hpp>
#include <falcon/segment_store.hpp>
#include <falcon/types.hpp>
#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/bandwidth_budget.hpp>

#include <unordered_map>
#include <vector>
#include <memory>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <atomic>
#include <cstdint>

namespace falcon {

class ProtocolRegistry;

// Forward declarations
class EventDispatcher;

/**
 * @brief 任务管理器配置
 */
struct TaskManagerConfig {
    NodeId node_id;                           ///< Persistent owner ID; empty generates a per-instance ID
    size_t max_concurrent_tasks = 5;        ///< 最大并发任务数
    size_t max_active_data_flows = 64;      ///< 跨协议活跃数据流总槽位
    size_t max_data_flows_per_task = 8;     ///< 单任务数据流上限
    size_t max_data_flows_per_host = 16;    ///< 单主机数据流上限
    size_t max_buffered_write_bytes = 64 * 1024 * 1024; ///< 尚未落盘的接收字节上限
    size_t write_buffer_low_watermark = 48 * 1024 * 1024; ///< 恢复读取的低水位
    size_t max_queue_size = 1000;           ///< 最大队列大小
    bool enable_task_priority = true;       ///< 启用任务优先级
    std::chrono::seconds task_timeout{3600}; ///< 任务超时时间（1小时）
    std::chrono::seconds cleanup_interval{60}; ///< 清理间隔
    bool auto_save_state = true;            ///< 自动保存任务状态
    std::string state_file;                 ///< 状态文件路径
    /// Per-engine output factory (DLC-106d); empty = default file output.
    DownloadOutputFactory output_factory;
    /// Per-engine source provider (content sha256 -> mirror URLs); empty = none.
    std::function<std::vector<std::string>(const std::string&)> pull_source_provider;
    SegmentBitmapStore segment_bitmap_store;
};

/**
 * @brief 任务管理器
 *
 * 负责管理所有下载任务的生命周期，包括：
 * - 任务队列管理
 * - 并发控制
 * - 任务调度
 * - 状态持久化
 * - 任务恢复
 */
class TaskManager {
public:
    /**
     * @brief 构造函数
     * @param config 配置选项
     * @param event_dispatcher 事件分发器
     */
    explicit TaskManager(const TaskManagerConfig& config = {},
                         EventDispatcher* event_dispatcher = nullptr);

    /**
     * @brief 析构函数
     */
    ~TaskManager();

    // Non-copyable, non-movable
    TaskManager(const TaskManager&) = delete;
    TaskManager& operator=(const TaskManager&) = delete;
    TaskManager(TaskManager&&) = delete;
    TaskManager& operator=(TaskManager&&) = delete;

    // === 任务管理 ===

    /**
     * @brief 添加任务
     * @param task 任务指针
     * @param priority 任务优先级
     * @return 任务ID
     */
    TaskId add_task(DownloadTask::Ptr task,
                    TaskPriority priority = TaskPriority::Normal);

    /**
     * @brief 启动任务
     * @param id 任务ID
     * @return 是否成功启动
     */
    bool start_task(TaskId id);

    /**
     * @brief 启动任务（带优先级）
     * @param id 任务ID
     * @param priority 任务优先级
     * @return 是否成功启动
     */
    bool start_task(TaskId id, TaskPriority priority);

    /**
     * @brief 获取任务
     * @param id 任务ID
     * @return 任务指针，如果不存在返回nullptr
     */
    DownloadTask::Ptr get_task(TaskId id) const;

    /// Get an owned point-in-time view with a globally distinguishable key.
    [[nodiscard]] std::optional<TaskSnapshot> get_task_snapshot(TaskId id) const;

    /// Get point-in-time views of all tasks currently retained by the manager.
    [[nodiscard]] std::vector<TaskSnapshot> get_task_snapshots() const;

    /// Stable owner ID used by this manager's task keys.
    [[nodiscard]] const NodeId& node_id() const noexcept;

    /**
     * @brief 获取所有任务
     * @return 任务列表
     */
    std::vector<DownloadTask::Ptr> get_all_tasks() const;

    /**
     * @brief 根据状态获取任务
     * @param status 任务状态
     * @return 任务列表
     */
    std::vector<DownloadTask::Ptr> get_tasks_by_status(TaskStatus status) const;

    /**
     * @brief 获取活跃任务
     * @return 活跃任务列表
     */
    std::vector<DownloadTask::Ptr> get_active_tasks() const;

    /**
     * @brief 移除任务
     * @param id 任务ID
     * @return 是否成功移除
     */
    bool remove_task(TaskId id);

    /// Roll back a newly inserted, not-yet-started task without emitting a
    /// status transition. Used when a higher-level persistence step fails.
    bool discard_unstarted_task(TaskId id);

    /**
     * @brief 清理已完成的任务
     * @return 清理的任务数量
     */
    size_t cleanup_finished_tasks();

    /**
     * @brief 设置终态任务自动清理周期
     *
     * 后台清理线程按该周期擦除终态（Completed/Failed/Cancelled）任务。
     * 需要"任务完成后保留在列表里、由用户显式清除"的宿主（桌面进程内
     * 引擎）可设为极大值等效禁用自动清理；显式清理仍走
     * cleanup_finished_tasks()。
     *
     * 立即生效：进行中的旧等待被打断并按新周期重新计时；周期变化本身
     * 不触发清扫（设大周期不会反向清掉已保留的终态任务）。
     *
     * 注意：构造时 cleanup_interval<=0 则清理线程根本不启动（完全禁用），
     * 运行期改值也无人消费；运行期启用自动清理需在构造时给正值。
     *
     * @param interval 清理周期
     */
    void set_cleanup_interval(std::chrono::seconds interval);

    // === 任务控制 ===

    /**
     * @brief 暂停任务
     * @param id 任务ID
     * @return 是否成功暂停
     */
    bool pause_task(TaskId id);

    /**
     * @brief 恢复任务
     * @param id 任务ID
     * @return 是否成功恢复
     */
    bool resume_task(TaskId id);

    /// Compare the stopped attempt with the snapshot used by the metadata probe.
    bool queue_replacement(const DownloadTask::Ptr& previous, const TaskSnapshot& expected,
                           const DownloadTask::Ptr& next);

    /**
     * @brief 取消任务
     * @param id 任务ID
     * @return 是否成功取消
     */
    bool cancel_task(TaskId id);

    /**
     * @brief 暂停所有任务
     */
    void pause_all();

    /// Stop accepting scheduled work, pause outstanding tasks and wait for
    /// actual session exits. On timeout return the task IDs still unwinding.
    [[nodiscard]] std::vector<TaskId> drain_for_shutdown(std::chrono::milliseconds timeout);

    /**
     * @brief 恢复所有任务
     */
    void resume_all();

    /**
     * @brief 取消所有任务
     */
    void cancel_all();

    /**
     * @brief 等待所有任务完成
     * @param timeout 超时时间
     * @return true if all tasks completed, false if timeout
     */
    bool wait_all(std::chrono::milliseconds timeout = std::chrono::milliseconds::max());

    // === 队列管理 ===

    /**
     * @brief 获取队列大小
     * @return 队列中的任务数量
     */
    size_t get_queue_size() const;

    /**
     * @brief 获取活跃任务数量
     * @return 正在下载的任务数量
     */
    size_t get_active_task_count() const;

    /**
     * @brief 获取最大并发数
     * @return 最大并发任务数
     */
    size_t get_max_concurrent_tasks() const;

    /**
     * @brief 设置最大并发数
     * @param max_tasks 最大任务数
     */
    void set_max_concurrent_tasks(size_t max_tasks);

    /**
     * @brief 注册引擎全局限速原子（非拥有指针，须比 TaskManager 活得久）
     *
     * 注册后协议处理器可经 IEventListener::query_speed_limit 查询到
     * 引擎全局限速（按并发槽位均摊后）与任务自身限速的综合结果
     * @param source 引擎持有的限速原子地址（std::atomic<BytesPerSecond>），
     *               nullptr 取消注册
     */
    void set_global_speed_source(std::atomic<std::uint64_t>* source);

    /// Share the engine-wide received-byte token bucket with every transfer session.
    void set_bandwidth_budget(std::shared_ptr<BandwidthBudget> budget);

    /// Set non-owning registry for native session-factory routing (set before start).
    void set_protocol_registry(ProtocolRegistry* registry);

    /// Runtime per-engine source/bitmap store injection (thread-safe).
    /// Replace the per-engine transfer output factory (DLC-106d).
    void set_output_factory(DownloadOutputFactory factory);
    void set_pull_source_provider(
        std::function<std::vector<std::string>(const std::string&)> provider);
    void set_segment_bitmap_store(SegmentBitmapStore store);

    /**
     * @brief 调整任务优先级
     * @param id 任务ID
     * @param priority 新优先级
     * @return 是否成功调整
     */
    bool adjust_task_priority(TaskId id, TaskPriority priority);

    // === 统计信息 ===

    /**
     * @brief 获取总体统计
     * @return 统计信息
     */
    struct Statistics {
        size_t total_tasks = 0;          ///< 总任务数
        size_t pending_tasks = 0;        ///< 等待中的任务
        size_t downloading_tasks = 0;    ///< 下载中的任务
        size_t paused_tasks = 0;         ///< 已暂停的任务
        size_t completed_tasks = 0;      ///< 已完成的任务
        size_t failed_tasks = 0;         ///< 失败的任务
        size_t cancelled_tasks = 0;      ///< 已取消的任务
        BytesPerSecond total_speed = 0;  ///< 总下载速度
        Bytes total_downloaded = 0;      ///< 总下载量
    };

    Statistics get_statistics() const;

    // === 状态持久化 ===

    /**
     * @brief 保存任务状态
     * @param file_path 状态文件路径
     * @return 是否成功保存
     */
    bool save_state(const std::string& file_path);

    /**
     * @brief 加载任务状态
     * @param file_path 状态文件路径
     * @return 是否成功加载
     */
    bool load_state(const std::string& file_path);

    /**
     * @brief 设置状态文件
     * @param file_path 状态文件路径
     */
    void set_state_file(const std::string& file_path);

    // === 内部事件 ===

    /**
     * @brief 任务状态变化回调
     * @param task_id 任务ID
     * @param old_status 旧状态
     * @param new_status 新状态
     */
    void on_task_status_changed(TaskId task_id,
                                TaskStatus old_status,
                                TaskStatus new_status);

    /**
     * @brief 任务进度更新回调
     * @param task_id 任务ID
     * @param progress 进度信息
     */
    void on_task_progress(TaskId task_id, const ProgressInfo& progress);

    /**
     * @brief 启动管理器
     */
    void start();

    /**
     * @brief 停止管理器
     */
    void stop();

    /**
     * @brief 检查是否正在运行
     * @return true if running
     */
    bool is_running() const;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace falcon
