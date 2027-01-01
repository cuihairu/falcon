/**
 * @file event_dispatcher.cpp
 * @brief 事件分发器实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include <falcon/event_dispatcher.hpp>
#include <algorithm>
#include <condition_variable>
#include <stdexcept>
#include <utility>

namespace falcon {

namespace {

// Guards reentrant shutdown/removal calls made from inside a callback.
thread_local bool tls_in_event_callback = false;

struct ListenerEntry {
    IEventListener* listener = nullptr;
    std::shared_ptr<std::atomic<bool>> active;
};

} // namespace

/**
 * @brief 事件分发器实现类
 */
class EventDispatcher::Impl {
public:
    explicit Impl(const EventDispatcherConfig& config)
        : config_(config)
        , running_(false)
        , processed_count_(0)
        , dropped_count_(0) {}

    ~Impl() {
        // Deactivate listeners first so already-posted host callbacks become
        // no-ops, then drain them before the dispatcher stops.
        deactivate_all_listeners();
        set_callback_executor(nullptr);
        stop(false);
    }

    void start() {
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (running_) return;
            running_ = true;
        }

        if (config_.enable_async_dispatch) {
            // 启动工作线程
            for (size_t i = 0; i < config_.thread_pool_size; ++i) {
                workers_.emplace_back([this] { worker_loop(); });
            }
        }
    }

    void stop(bool wait_for_completion) {
        {
            // 持 queue_mutex_ 写 running_：worker 的 cv 谓词在同一路径上读它，
            // 否则存在丢失唤醒窗口（worker 检查谓词后、进入 wait 前被
            // notify_all 越过，之后无人再唤醒，join() 永远等待）
            std::lock_guard<std::mutex> lock(queue_mutex_);
            if (!running_) return;
            running_ = false;
        }
        cv_.notify_all();

        // 等待所有工作线程退出（running_ 置为 false 后不会再处理队列）
        for (auto& worker : workers_) {
            if (worker.joinable()) {
                worker.join();
            }
        }
        workers_.clear();

        if (wait_for_completion) {
            // 同步清空队列，避免遗留事件导致 stop(true) 卡住
            while (true) {
                std::shared_ptr<EventData> event;
                {
                    std::lock_guard<std::mutex> lock(queue_mutex_);
                    if (event_queue_.empty()) break;
                    event = event_queue_.front();
                    event_queue_.pop();
                }
                if (event) {
                    process_event(event);
                    ++processed_count_;
                }
            }
        }
    }

    bool dispatch(std::shared_ptr<EventData> event) {
        if (!event) return false;

        if (!config_.enable_async_dispatch) {
            // 同步模式下立即处理（不入队）
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                ++processing_events_;
            }
            process_event(event);
            ++processed_count_;
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                --processing_events_;
            }
            drained_cv_.notify_all();
        } else {
            {
                std::unique_lock<std::mutex> lock(queue_mutex_);

                // Only replace adjacent progress, never cross a status/error
                // boundary. The durable channel is independent of this queue.
                if (event->type == EventType::Progress && !event_queue_.empty() &&
                    event_queue_.back()->type == EventType::Progress &&
                    event_queue_.back()->task_id == event->task_id) {
                    event_queue_.back() = std::move(event);
                    return true;
                }

                // 检查队列大小
                if (event_queue_.size() >= config_.max_queue_size) {
                    ++dropped_count_;
                    return false;
                }

                event_queue_.push(event);
            }
            // 异步模式下通知工作线程
            cv_.notify_one();
        }

        return true;
    }

    void dispatch_sync(std::shared_ptr<EventData> event) {
        if (!event) return;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            ++processing_events_;
        }
        process_event(event);
        ++processed_count_;
        {
            std::lock_guard<std::mutex> lock(queue_mutex_);
            --processing_events_;
        }
        drained_cv_.notify_all();
    }

    void add_listener(IEventListener* listener) {
        if (!listener) return;

        std::lock_guard<std::mutex> lock(listeners_mutex_);
        listeners_.push_back(ListenerEntry{listener,
            std::make_shared<std::atomic<bool>>(true)});
    }

    void remove_listener(IEventListener* listener) {
        if (!listener) return;

        {
            std::lock_guard<std::mutex> lock(listeners_mutex_);
            listeners_.erase(
                std::remove_if(listeners_.begin(), listeners_.end(),
                    [&](const ListenerEntry& e) {
                        if (e.listener == listener) {
                            e.active->store(false);
                            return true;
                        }
                        return false;
                    }),
                listeners_.end()
            );
        }
        if (!tls_in_event_callback && has_callback_executor()) drain_callbacks();
    }

    void clear_listeners() {
        deactivate_all_listeners();
        if (!tls_in_event_callback && has_callback_executor()) drain_callbacks();
    }

    void set_callback_executor(EventCallbackExecutor executor) {
        if (tls_in_event_callback) return;
        drain_callbacks();
        std::lock_guard<std::mutex> lock(queue_mutex_);
        executor_ = std::move(executor);
    }

    void drain_callbacks() {
        if (tls_in_event_callback) return;
        std::unique_lock<std::mutex> lock(queue_mutex_);
        // A dispatcher that was never started (or was stopped without
        // wait_for_completion) has no worker to consume event_queue_; waiting
        // for it to empty would deadlock on destruction (e.g.
        // EventDispatcherTest.DropWhenNotRunning).
        drained_cv_.wait(lock, [this] {
            return pending_callbacks_ == 0 && processing_events_ == 0 &&
                   (!running_ || event_queue_.empty());
        });
    }

    size_t get_listener_count() const {
        std::lock_guard<std::mutex> lock(listeners_mutex_);
        return listeners_.size();
    }

    size_t get_queue_size() const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return event_queue_.size();
    }

    uint64_t get_pending_callback_count() const {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return pending_callbacks_;
    }

    uint64_t get_processed_count() const {
        return processed_count_;
    }

    uint64_t get_dropped_count() const {
        return dropped_count_;
    }

    bool is_running() const {
        return running_;
    }

private:
    void worker_loop() {
        while (running_) {
            // The listener registry already serializes callbacks. Serialize
            // dequeue as well so a later worker cannot overtake its predecessor.
            std::unique_lock<std::mutex> delivery(delivery_mutex_);
            std::shared_ptr<EventData> event;

            {
                std::unique_lock<std::mutex> lock(queue_mutex_);
                cv_.wait(lock, [this] { return !event_queue_.empty() || !running_; });

                if (!running_) break;

                if (!event_queue_.empty()) {
                    event = event_queue_.front();
                    event_queue_.pop();
                    ++processing_events_;
                }
            }

            if (event) {
                process_event(event);
                ++processed_count_;
                {
                    std::lock_guard<std::mutex> lock(queue_mutex_);
                    --processing_events_;
                }
                drained_cv_.notify_all();
            }
        }
    }

    void deactivate_all_listeners() {
        std::lock_guard<std::mutex> lock(listeners_mutex_);
        for (auto& entry : listeners_) entry.active->store(false);
        listeners_.clear();
    }

    bool has_callback_executor() {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        return static_cast<bool>(executor_);
    }

    static void invoke_listeners(
        const std::vector<ListenerEntry>& snapshot,
        const std::shared_ptr<EventData>& event) {
        struct CallbackScope {
            CallbackScope() { tls_in_event_callback = true; }
            ~CallbackScope() { tls_in_event_callback = false; }
        } scope;

        for (const auto& entry : snapshot) {
            if (!entry.listener || !entry.active->load()) continue;
            auto* listener = entry.listener;
            switch (event->type) {
                case EventType::StatusChanged: {
                    auto* e = static_cast<StatusChangedEvent*>(event.get());
                    listener->on_status_changed(e->task_id, e->old_status, e->new_status);
                    break;
                }
                case EventType::Progress: {
                    auto* e = static_cast<ProgressEvent*>(event.get());
                    listener->on_progress(e->progress);
                    break;
                }
                case EventType::Error: {
                    auto* e = static_cast<ErrorEvent*>(event.get());
                    listener->on_error(e->task_id, e->error_message);
                    break;
                }
                case EventType::Completed: {
                    auto* e = static_cast<CompletedEvent*>(event.get());
                    listener->on_completed(e->task_id, e->output_path);
                    break;
                }
                case EventType::FileInfo: {
                    auto* e = static_cast<FileInfoEvent*>(event.get());
                    listener->on_file_info(e->task_id, e->file_info);
                    break;
                }
                default:
                    // 自定义事件暂不处理
                    break;
            }
        }
    }

    void process_event(std::shared_ptr<EventData> event) {
        if (!event) return;

        EventCallbackExecutor executor;
        std::vector<ListenerEntry> snapshot;
        {
            std::lock_guard<std::mutex> lock(listeners_mutex_);
            std::lock_guard<std::mutex> queue_lock(queue_mutex_);
            executor = executor_;
            if (executor) {
                snapshot = listeners_;
                ++pending_callbacks_;
            }
        }
        if (!executor) {
            // Default path: invoke under listeners_mutex_ so remove_listener()
            // drains any in-flight callback before returning.
            std::lock_guard<std::mutex> lock(listeners_mutex_);
            invoke_listeners(listeners_, event);
            return;
        }
        try {
            executor([this, event, snapshot = std::move(snapshot)]() mutable {
                try {
                    invoke_listeners(snapshot, event);
                } catch (...) {
                    // Host callback failures never propagate into the executor.
                }
                {
                    std::lock_guard<std::mutex> lock(queue_mutex_);
                    --pending_callbacks_;
                }
                drained_cv_.notify_all();
            });
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(queue_mutex_);
                --pending_callbacks_;
            }
            drained_cv_.notify_all();
        }
    }

    EventDispatcherConfig config_;
    std::atomic<bool> running_;

    // 事件队列
    std::mutex delivery_mutex_;
    mutable std::mutex queue_mutex_;
    std::queue<std::shared_ptr<EventData>> event_queue_;
    std::condition_variable cv_;

    // 工作线程
    std::vector<std::thread> workers_;

    // 监听器列表
    mutable std::mutex listeners_mutex_;
    std::vector<ListenerEntry> listeners_;

    // 宿主回调执行器与在途回调计数（MOB-009）；状态与 queue_mutex_ 共用，
    // 使 drain_callbacks() 能在一个条件变量上同时等待队列与已投递回调。
    std::condition_variable drained_cv_;
    EventCallbackExecutor executor_;
    std::uint64_t pending_callbacks_ = 0;
    std::uint64_t processing_events_ = 0;

    // 统计信息
    std::atomic<uint64_t> processed_count_;
    std::atomic<uint64_t> dropped_count_;
};

// EventDispatcher 实现
EventDispatcher::EventDispatcher(const EventDispatcherConfig& config)
    : impl_(std::make_unique<Impl>(config)) {}

EventDispatcher::~EventDispatcher() = default;

void EventDispatcher::add_listener(IEventListener* listener) {
    impl_->add_listener(listener);
}

void EventDispatcher::remove_listener(IEventListener* listener) {
    impl_->remove_listener(listener);
}

void EventDispatcher::clear_listeners() {
    impl_->clear_listeners();
}

void EventDispatcher::set_callback_executor(EventCallbackExecutor executor) {
    impl_->set_callback_executor(std::move(executor));
}

void EventDispatcher::drain_callbacks() {
    impl_->drain_callbacks();
}

size_t EventDispatcher::get_listener_count() const {
    return impl_->get_listener_count();
}

bool EventDispatcher::dispatch(std::shared_ptr<EventData> event) {
    return impl_->dispatch(event);
}

void EventDispatcher::dispatch_sync(std::shared_ptr<EventData> event) {
    impl_->dispatch_sync(event);
}

void EventDispatcher::dispatch_status_changed(TaskId task_id,
                                              TaskStatus old_status,
                                              TaskStatus new_status) {
    auto event = std::make_shared<StatusChangedEvent>(task_id, old_status, new_status);
    dispatch(event);
}

void EventDispatcher::dispatch_progress(TaskId task_id, const ProgressInfo& progress) {
    auto event = std::make_shared<ProgressEvent>(task_id, progress);
    dispatch(event);
}

void EventDispatcher::dispatch_error(TaskId task_id, const std::string& error_message) {
    auto event = std::make_shared<ErrorEvent>(task_id, error_message);
    dispatch(event);
}

void EventDispatcher::dispatch_completed(TaskId task_id,
                                         const std::string& output_path,
                                         Bytes total_size,
                                         Duration duration) {
    auto event = std::make_shared<CompletedEvent>(task_id, output_path, total_size, duration);
    dispatch(event);
}

void EventDispatcher::dispatch_file_info(TaskId task_id, const FileInfo& info) {
    auto event = std::make_shared<FileInfoEvent>(task_id, info);
    dispatch(event);
}

void EventDispatcher::dispatch_custom(const std::string& event_name,
                                      const std::string& data,
                                      TaskId task_id) {
    auto event = std::make_shared<CustomEvent>(event_name, data, task_id);
    dispatch(event);
}

void EventDispatcher::start() {
    impl_->start();
}

void EventDispatcher::stop(bool wait_for_completion) {
    impl_->stop(wait_for_completion);
}

bool EventDispatcher::is_running() const {
    return impl_->is_running();
}

size_t EventDispatcher::get_queue_size() const {
    return impl_->get_queue_size();
}

uint64_t EventDispatcher::get_pending_callback_count() const {
    return impl_->get_pending_callback_count();
}

uint64_t EventDispatcher::get_processed_count() const {
    return impl_->get_processed_count();
}

uint64_t EventDispatcher::get_dropped_count() const {
    return impl_->get_dropped_count();
}

} // namespace falcon
