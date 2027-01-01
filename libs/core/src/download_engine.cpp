/**
 * @file download_engine.cpp
 * @brief 下载引擎实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include <falcon/download_engine.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/logger.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/event_dispatcher.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/protocol_handler_extension.hpp>
#include <falcon/output_reservation.hpp>
#include <falcon/bandwidth_budget.hpp>
#include <algorithm>
#include <filesystem>
#include <mutex>
#include <string_view>
#include <unordered_map>

// 临时日志宏
#define LOG_ERROR(msg) falcon::log_error(msg)

namespace falcon {

namespace {

/**
 * @brief 格式化字节数为人类可读格式
 */
std::string format_bytes(uint64_t bytes) {
    static const char* units[] = {"B", "KB", "MB", "GB", "TB"};
    int unit = 0;
    double size = static_cast<double>(bytes);
    while (size >= 1024.0 && unit < 4) {
        size /= 1024.0;
        ++unit;
    }
    if (unit == 0) {
        return std::to_string(bytes) + " " + units[0];
    }
    char buffer[32];
    snprintf(buffer, sizeof(buffer), "%.1f %s", size, units[unit]);
    return buffer;
}

}  // namespace

/**
 * @brief 下载引擎实现类
 */
class DownloadEngine::Impl {
public:
    explicit Impl(const EngineConfig& config)
        : config_(config)
        , bandwidth_budget_(std::make_shared<BandwidthBudget>(
              config.global_speed_limit, std::max<std::size_t>(1, config.global_speed_burst)))
        , task_manager_([&] {
              TaskManagerConfig tm;
              tm.node_id = config_.node_id;
              tm.max_concurrent_tasks = std::max<std::size_t>(1, config_.max_concurrent_tasks);
              tm.max_active_data_flows = config_.max_active_data_flows;
              tm.max_data_flows_per_task = config_.max_data_flows_per_task;
              tm.max_data_flows_per_host = config_.max_data_flows_per_host;
              tm.output_factory = config_.output_factory;
              tm.pull_source_provider = config_.pull_source_provider;
              tm.segment_bitmap_store = config_.segment_bitmap_store;
              tm.max_buffered_write_bytes = config_.max_buffered_write_bytes;
              tm.write_buffer_low_watermark = config_.write_buffer_low_watermark;
              return tm;
          }(),
          &event_dispatcher_)
        , global_speed_limiter_(config.global_speed_limit)
        , global_upload_speed_limiter_(0)
        , next_task_id_(1) {

        // SDK-011: log level is instance configuration only; never mutate the
        // process-wide logger from one engine's constructor, otherwise creating
        // or destroying an instance changes another instance's environment.
        if (config_.global_speed_limit > 0) {
            FALCON_LOG_INFO_STREAM("Global speed limit: "
                << format_bytes(config_.global_speed_limit) << "/s");
        }

        // 启动事件分发器
        event_dispatcher_.start();

        // 启动任务管理器
        task_manager_.set_protocol_registry(&protocol_registry_);
        task_manager_.start();

        // 暴露全局限速原子给协议处理器（handler 经 listener 查询限速）
        task_manager_.set_global_speed_source(&global_speed_limiter_);
        task_manager_.set_bandwidth_budget(bandwidth_budget_);
    }

    ~Impl() {
        // 停止所有任务
        task_manager_.cancel_all();
        task_manager_.stop();

        // 停止事件分发器
        event_dispatcher_.stop();
    }

    void check_task_capability(const std::string& url,
                               const std::string& protocol_hint) const {
        std::shared_ptr<const CapabilityPolicy> policy;
        {
            std::lock_guard<std::mutex> lock(capability_policy_mutex_);
            policy = capability_policy_;
        }
        if (!policy) return;
        const auto decision = policy->authorize_task_url(url, protocol_hint);
        if (!decision.allowed) {
            throw CapabilityDeniedException(decision);
        }
    }

    void set_capability_policy(std::shared_ptr<const CapabilityPolicy> policy) {
        std::lock_guard<std::mutex> lock(capability_policy_mutex_);
        capability_policy_ = std::move(policy);
    }

    std::shared_ptr<const CapabilityPolicy> capability_policy() const {
        std::lock_guard<std::mutex> lock(capability_policy_mutex_);
        return capability_policy_;
    }

    CapabilityDecision query_capability(
        const CapabilityRequest& request,
        const std::set<std::string>& task_grants) const {
        auto policy = capability_policy();
        if (!policy) {
            return CapabilityDecision{true, CapabilityLayer::Effective, "allowed",
                                      "no capability policy installed"};
        }
        return policy->query(request, task_grants);
    }

    DownloadTask::Ptr add_task(const std::string& url,
                               const DownloadOptions& options) {
        if (url.empty()) {
            throw InvalidURLException("Empty URL");
        }
        check_task_capability(url, options.protocol_hint);

        // 查找协议处理器
        auto* handler = protocol_registry_.get_handler_for_url(url, options.protocol_hint);
        if (!handler && !protocol_registry_.has_native_protocol_for_url(url, options.protocol_hint)) {
            throw UnsupportedProtocolException("No handler for URL: " + url);
        }

        // 创建任务
        TaskId id = next_task_id_++;
        return add_task_object(id, url, options, handler);
    }

    DownloadTask::Ptr add_task_as_id(TaskId id,
                                     const std::string& url,
                                     const DownloadOptions& options) {
        if (url.empty()) {
            throw InvalidURLException("Empty URL");
        }
        check_task_capability(url, options.protocol_hint);

        auto* handler = protocol_registry_.get_handler_for_url(url, options.protocol_hint);
        if (!handler && !protocol_registry_.has_native_protocol_for_url(url, options.protocol_hint)) {
            throw UnsupportedProtocolException("No handler for URL: " + url);
        }

        if (task_manager_.get_task(id) != nullptr) {
            return nullptr;  // id 已被占用（重复恢复或与新任务撞车）
        }
        // 计数器推到 id 之上（CAS 语义与 set_next_task_id 相同——绝不
        // 回退）：后续自动分配不会撞上恢复进来的 id
        TaskId current = next_task_id_.load();
        while (current <= id &&
               !next_task_id_.compare_exchange_weak(current, id + 1)) {
        }
        return add_task_object(id, url, options, handler);
    }

private:
    // add_task/add_task_as_id 共用主体：handler 已解析、id 已确定
    DownloadTask::Ptr add_task_object(TaskId id,
                                      const std::string& url,
                                      const DownloadOptions& options,
                                      IProtocolHandler* handler) {
        auto task = std::make_shared<DownloadTask>(id, url, options);

        // 设置协议处理器
        task->set_handler(handler
            ? std::shared_ptr<IProtocolHandler>(handler, [](IProtocolHandler*) {})
            : nullptr);

        // 生成输出路径
        const bool has_custom_dir =
            !options.output_directory.empty() && options.output_directory != ".";
        std::filesystem::path out_dir =
            has_custom_dir ? std::filesystem::path(options.output_directory) : std::filesystem::path();

        std::filesystem::path out_path;
        if (!options.output_filename.empty()) {
            std::filesystem::path filename(options.output_filename);
            if (has_custom_dir && filename.is_relative()) {
                out_path = out_dir / filename;
            } else {
                out_path = filename;
            }
        } else {
            // No filename specified: derive from URL.
            std::string filename = "download";
            auto pos = url.rfind('/');
            if (pos != std::string::npos && pos + 1 < url.size()) {
                filename = url.substr(pos + 1);
                // Remove query string if present
                auto query_pos = filename.find('?');
                if (query_pos != std::string::npos) {
                    filename = filename.substr(0, query_pos);
                }
                if (filename.empty()) {
                    filename = "download";
                }
            }
            out_path = has_custom_dir ? (out_dir / filename) : std::filesystem::path(filename);
        }

        if (options.create_directory) {
            std::error_code ec;
            auto parent = out_path.parent_path();
            if (!parent.empty()) {
                std::filesystem::create_directories(parent, ec);
                if (ec) {
                    throw FileIOException("Failed to create output directory: " + ec.message());
                }
            }
        }

        task->set_output_path(out_path.string());
        task->set_output_reservation(OutputReservation::acquire(
            out_path.string(), options.overwrite_existing));

        if (config_.checkpoint_sink) {
            task->bind_checkpoint_sink(config_.checkpoint_sink, task_manager_.node_id());
        }

        // 添加到任务管理器
        if (task_manager_.add_task(task, TaskPriority::Normal) == INVALID_TASK_ID) {
            return nullptr;  // duplicate id raced with another add
        }

        return task;
    }

public:
    std::vector<DownloadTask::Ptr> add_tasks(
        const std::vector<std::string>& urls,
        const DownloadOptions& options) {

        std::vector<DownloadTask::Ptr> tasks;
        tasks.reserve(urls.size());

        for (std::size_t index = 0; index < urls.size(); ++index) {
            try {
                auto task = add_task(urls[index], options);
                if (task) {
                    tasks.push_back(task);
                }
            } catch (const std::exception&) {
                LOG_ERROR("Failed to add batch task at index " + std::to_string(index));
            }
        }

        return tasks;
    }

    DownloadTask::Ptr get_task(TaskId id) const {
        return task_manager_.get_task(id);
    }

    std::optional<TaskSnapshot> get_task_snapshot(TaskId id) const {
        return task_manager_.get_task_snapshot(id);
    }

    std::vector<TaskSnapshot> get_task_snapshots() const {
        return task_manager_.get_task_snapshots();
    }

    const NodeId& node_id() const noexcept {
        return task_manager_.node_id();
    }

    std::vector<DownloadTask::Ptr> get_all_tasks() const {
        return task_manager_.get_all_tasks();
    }

    std::vector<DownloadTask::Ptr> get_tasks_by_status(TaskStatus status) const {
        return task_manager_.get_tasks_by_status(status);
    }

    std::vector<DownloadTask::Ptr> get_active_tasks() const {
        return task_manager_.get_active_tasks();
    }

    bool remove_task(TaskId id) {
        return task_manager_.remove_task(id);
    }

    bool discard_unstarted_task(TaskId id) {
        return task_manager_.discard_unstarted_task(id);
    }

    size_t remove_finished_tasks() {
        return task_manager_.cleanup_finished_tasks();
    }

    void set_cleanup_interval(std::chrono::seconds interval) {
        task_manager_.set_cleanup_interval(interval);
    }

    bool start_task(TaskId id) {
        return task_manager_.start_task(id);
    }

    bool pause_task(TaskId id) {
        return task_manager_.pause_task(id);
    }

    RefreshStatus refresh_task_url(TaskId id, const std::string& replacement_url,
                                   const std::string& confirmed_sha256) {
        auto previous = task_manager_.get_task(id);
        if (!previous) return RefreshStatus::NotFound;
        auto saved = previous->snapshot(task_manager_.node_id());
        if (saved.status != TaskStatus::Paused && saved.status != TaskStatus::Failed)
            return RefreshStatus::Busy;
        const auto handler = previous->get_handler();
        auto* provider = dynamic_cast<ISourceRefreshProvider*>(handler.get());
        if (!provider || !previous->options().resume_enabled ||
            previous->options().pull_multi_source) return RefreshStatus::Unsupported;
        if (replacement_url.empty() || replacement_url == saved.url)
            return RefreshStatus::InvalidUrl;
        auto options = previous->options();
        // A signed replacement link is self-contained. Never forward the
        // old source's cookies, headers, login or referer to the probe or GET.
        options.headers.clear();
        options.referer.clear();
        options.http_username.clear();
        options.http_password.clear();
        options.client_certificate.clear();
        options.client_private_key.clear();
        options.cookie_file.clear();
        options.cookie_jar.clear();
        options.user_agent = DownloadOptions{}.user_agent;
        options.verify_ssl = true;

        RefreshPlan plan;
        try {
            check_task_capability(replacement_url, options.protocol_hint);
            auto* replacement = protocol_registry_.get_handler_for_url(replacement_url, options.protocol_hint);
            if (replacement != handler.get()) return RefreshStatus::Unsupported;
            plan = provider->validate_replacement(
                saved.url, replacement_url, saved.output_path, options,
                confirmed_sha256, previous->file_info().resume_scope);
        } catch (const CapabilityDeniedException&) {
            return RefreshStatus::CapabilityDenied;
        } catch (const std::exception&) {
            return RefreshStatus::ProbeFailed;
        }
        if (plan.status != RefreshStatus::Validated) return plan.status;
        if (plan.info.total_size == 0 || plan.info.resume_scope.empty())
            return RefreshStatus::IdentityUnknown;
        if (saved.total_bytes && saved.total_bytes != plan.info.total_size)
            return RefreshStatus::ContentChanged;

        // Replacing the immutable task object keeps existing readers' URL and
        // options references valid. The manager publishes the new handle only
        // after checking that the probed generation is still quiescent.
        if (plan.stream) options.max_connections = 1;
        auto next = std::make_shared<DownloadTask>(id, replacement_url, options);
        next->set_handler(handler);
        next->set_output_path(saved.output_path);
        next->set_file_info(plan.info);
        next->set_priority(saved.priority);
        const auto expected = saved;
        saved.status = TaskStatus::Pending;
        saved.total_bytes = plan.info.total_size;
        if (!next->restore_checkpoint(saved)) return RefreshStatus::Busy;
        if (config_.checkpoint_sink)
            next->bind_checkpoint_sink(config_.checkpoint_sink, task_manager_.node_id());
        return task_manager_.queue_replacement(previous, expected, next)
            ? RefreshStatus::Queued : RefreshStatus::Busy;
    }

    bool resume_task(TaskId id) {
        return task_manager_.resume_task(id);
    }

    bool cancel_task(TaskId id) {
        return task_manager_.cancel_task(id);
    }

    std::vector<TaskId> drain_for_shutdown(std::chrono::milliseconds timeout) {
        return task_manager_.drain_for_shutdown(timeout);
    }

    void pause_all() {
        task_manager_.pause_all();
    }

    void resume_all() {
        task_manager_.resume_all();
    }

    void cancel_all() {
        task_manager_.cancel_all();
    }

    void wait_all() {
        task_manager_.wait_all();
    }

    void register_handler(std::unique_ptr<IProtocolHandler> handler) {
        if (handler) {
            handler->set_global_upload_speed_limit(global_upload_speed_limiter_.load());
            // 注册时即接线扩展接口（委托类插件注册后立即可拿到 registry）
            setup_handler_registry(handler.get(), &protocol_registry_);
            protocol_registry_.register_handler(std::move(handler));
        }
    }

    void register_protocol(std::unique_ptr<ITransferProtocol> protocol) {
        protocol_registry_.register_protocol(std::move(protocol));
    }

    void register_handler_factory(ProtocolHandlerFactory factory) {
        // 立即创建并注册：此前的入队路径只在构造期被消费
        // （load_all_handlers 在构造函数中执行，此时队列恒空），
        // 构造后注册的工厂永远不会被调用——静默无效
        if (!factory) return;
        auto handler = factory();
        if (handler) {
            handler->set_global_upload_speed_limit(global_upload_speed_limiter_.load());
            setup_handler_registry(handler.get(), &protocol_registry_);
            protocol_registry_.register_handler(std::move(handler));
        }
    }

    std::vector<std::string> get_supported_protocols() const {
        return protocol_registry_.supported_protocols();
    }

    bool is_url_supported(const std::string& url) const {
        return protocol_registry_.supports_url(url);
    }

    void add_listener(IEventListener* listener) {
        event_dispatcher_.add_listener(listener);
    }

    void remove_listener(IEventListener* listener) {
        event_dispatcher_.remove_listener(listener);
    }

    void set_event_callback_executor(EventCallbackExecutor executor) {
        event_dispatcher_.set_callback_executor(std::move(executor));
    }

    void drain_event_callbacks() {
        event_dispatcher_.drain_callbacks();
    }

    const EngineConfig& config() const noexcept {
        return config_;
    }

    void set_log_level(int level) {
        config_.log_level = level;
    }

    void set_global_speed_limit(BytesPerSecond bytes_per_second) {
        config_.global_speed_limit = bytes_per_second;
        const auto old_limit = global_speed_limiter_.exchange(bytes_per_second);
        bandwidth_budget_->set_rate(bytes_per_second);

        // 只在值真正改变时记录日志和广播事件
        if (old_limit != bytes_per_second) {
            FALCON_LOG_INFO_STREAM("Global speed limit changed: "
                << (old_limit > 0 ? format_bytes(old_limit) + "/s" : "unlimited")
                << " -> "
                << (bytes_per_second > 0 ? format_bytes(bytes_per_second) + "/s" : "unlimited"));

            // 广播全局配置变更事件
            event_dispatcher_.dispatch_custom(
                "global_config_changed",
                "{\"type\":\"speed_limit\",\"value\":" + std::to_string(bytes_per_second) + "}",
                INVALID_TASK_ID
            );
        }
    }

    void set_max_concurrent_tasks(std::size_t max_tasks) {
        config_.max_concurrent_tasks = max_tasks;
        task_manager_.set_max_concurrent_tasks(max_tasks);
    }

    void set_output_factory(DownloadOutputFactory factory) {
        task_manager_.set_output_factory(std::move(factory));
    }

    void set_pull_source_provider(
        std::function<std::vector<std::string>(const std::string&)> provider) {
        task_manager_.set_pull_source_provider(std::move(provider));
    }

    void set_segment_bitmap_store(SegmentBitmapStore store) {
        task_manager_.set_segment_bitmap_store(std::move(store));
    }

    BytesPerSecond get_global_speed_limit() const {
        return global_speed_limiter_.load();
    }

    void set_global_upload_speed_limit(BytesPerSecond bytes_per_second) {
        global_upload_speed_limiter_.store(bytes_per_second);
        for (const auto& protocol : protocol_registry_.supported_protocols()) {
            if (auto* handler = protocol_registry_.get_handler(protocol)) {
                handler->set_global_upload_speed_limit(bytes_per_second);
            }
        }
    }

    BytesPerSecond get_global_upload_speed_limit() const {
        return global_upload_speed_limiter_.load();
    }

    std::size_t get_max_concurrent_tasks() const {
        return task_manager_.get_max_concurrent_tasks();
    }

    BytesPerSecond get_total_speed() const {
        auto stats = task_manager_.get_statistics();
        return stats.total_speed;
    }

    std::size_t get_active_task_count() const {
        return task_manager_.get_active_task_count();
    }

    std::size_t get_total_task_count() const {
        auto stats = task_manager_.get_statistics();
        return stats.total_tasks;
    }

    void set_next_task_id(TaskId id) {
        // 新任务 id 必须严格大于 last_id；CAS 循环保证与并发的 add_task 不互相回退
        TaskId current = next_task_id_.load();
        while (current <= id &&
               !next_task_id_.compare_exchange_weak(current, id + 1)) {
        }
    }

    bool adjust_task_priority(TaskId id, TaskPriority priority) {
        return task_manager_.adjust_task_priority(id, priority);
    }

    void register_builtin_handlers(void (*loader)(ProtocolRegistry&)) {
        if (loader) {
            loader(protocol_registry_);
        }
        setup_handler_registry(&protocol_registry_);
    }

    void setup_handler_registry(IProtocolHandler* handler, ProtocolRegistry* registry) {
        if (!handler || !registry) return;

        // 检查是否支持扩展接口
        if (auto* ext = get_extension(handler)) {
            ext->set_protocol_registry(registry);
        }
    }

    void setup_handler_registry(ProtocolRegistry* registry) {
        // 遍历所有已注册的处理器并设置 registry
        auto protocols = registry->supported_protocols();
        for (const auto& protocol : protocols) {
            auto* handler = registry->get_handler(protocol);
            setup_handler_registry(handler, registry);
        }
    }

private:
    EngineConfig config_;
    ProtocolRegistry protocol_registry_;
    EventDispatcher event_dispatcher_;
    std::shared_ptr<BandwidthBudget> bandwidth_budget_;
    TaskManager task_manager_;

    std::atomic<BytesPerSecond> global_speed_limiter_;
    std::atomic<BytesPerSecond> global_upload_speed_limiter_;
    std::atomic<TaskId> next_task_id_;
    mutable std::mutex capability_policy_mutex_;
    std::shared_ptr<const CapabilityPolicy> capability_policy_;
};

// DownloadEngine 实现
DownloadEngine::DownloadEngine()
    : impl_(std::make_unique<Impl>(EngineConfig{})) {
}

DownloadEngine::DownloadEngine(const EngineConfig& config)
    : impl_(std::make_unique<Impl>(config)) {
}

DownloadEngine::~DownloadEngine() = default;

void DownloadEngine::register_builtin_handlers(void (*loader)(ProtocolRegistry&)) {
    impl_->register_builtin_handlers(loader);
}

DownloadTask::Ptr DownloadEngine::add_task(const std::string& url,
                                            const DownloadOptions& options) {
    return impl_->add_task(url, options);
}

DownloadTask::Ptr DownloadEngine::add_task_as_id(
    TaskId id, const std::string& url, const DownloadOptions& options) {
    return impl_->add_task_as_id(id, url, options);
}

std::vector<DownloadTask::Ptr> DownloadEngine::add_tasks(
    const std::vector<std::string>& urls,
    const DownloadOptions& options) {
    return impl_->add_tasks(urls, options);
}

std::vector<BatchAddResult> DownloadEngine::add_tasks_detailed(
    const std::vector<std::string>& urls, const DownloadOptions& options) {
    std::vector<BatchAddResult> results;
    results.reserve(urls.size());
    std::unordered_map<std::string_view, std::size_t> first;
    first.reserve(urls.size());
    for (const auto& url : urls) {
        const auto index = results.size();
        results.push_back({index, BatchAddStatus::Failed, std::nullopt, std::nullopt});
        auto& result = results.back();
        if (url.empty()) {
            result.status = BatchAddStatus::InvalidUrl;
            continue;
        }
        const auto [it, inserted] = first.emplace(url, index);
        if (!inserted) {
            result.status = BatchAddStatus::Duplicate;
            result.duplicate_of = it->second;
            continue;
        }
        try {
            if (auto task = add_task(url, options)) {
                result.task_id = task->id();
                result.status = BatchAddStatus::Created;
            }
        } catch (const InvalidURLException&) {
            result.status = BatchAddStatus::InvalidUrl;
        } catch (const UnsupportedProtocolException&) {
            result.status = BatchAddStatus::UnsupportedProtocol;
        } catch (const CapabilityDeniedException&) {
            result.status = BatchAddStatus::CapabilityDenied;
        } catch (const FileIOException&) {
            result.status = BatchAddStatus::FileError;
        } catch (const std::filesystem::filesystem_error&) {
            result.status = BatchAddStatus::FileError;
        } catch (const std::bad_alloc&) {
            throw;
        } catch (const std::exception&) {
            // Exception messages can contain signed URLs or local paths.
            result.status = BatchAddStatus::Failed;
        }
    }
    return results;
}

DownloadTask::Ptr DownloadEngine::get_task(TaskId id) const {
    return impl_->get_task(id);
}

std::optional<TaskSnapshot> DownloadEngine::get_task_snapshot(TaskId id) const {
    return impl_->get_task_snapshot(id);
}

std::vector<TaskSnapshot> DownloadEngine::get_task_snapshots() const {
    return impl_->get_task_snapshots();
}

const NodeId& DownloadEngine::node_id() const noexcept {
    return impl_->node_id();
}

std::vector<DownloadTask::Ptr> DownloadEngine::get_all_tasks() const {
    return impl_->get_all_tasks();
}

std::vector<DownloadTask::Ptr> DownloadEngine::get_tasks_by_status(TaskStatus status) const {
    return impl_->get_tasks_by_status(status);
}

std::vector<DownloadTask::Ptr> DownloadEngine::get_active_tasks() const {
    return impl_->get_active_tasks();
}

bool DownloadEngine::remove_task(TaskId id) {
    return impl_->remove_task(id);
}

bool DownloadEngine::discard_unstarted_task(TaskId id) {
    return impl_->discard_unstarted_task(id);
}

size_t DownloadEngine::remove_finished_tasks() {
    return impl_->remove_finished_tasks();
}

void DownloadEngine::set_cleanup_interval(std::chrono::seconds interval) {
    impl_->set_cleanup_interval(interval);
}

bool DownloadEngine::start_task(TaskId id) {
    return impl_->start_task(id);
}

bool DownloadEngine::pause_task(TaskId id) {
    return impl_->pause_task(id);
}

RefreshStatus DownloadEngine::refresh_task_url(
    TaskId id, const std::string& replacement_url, const std::string& confirmed_sha256) {
    return impl_->refresh_task_url(id, replacement_url, confirmed_sha256);
}

bool DownloadEngine::resume_task(TaskId id) {
    return impl_->resume_task(id);
}

bool DownloadEngine::cancel_task(TaskId id) {
    return impl_->cancel_task(id);
}

std::vector<TaskId> DownloadEngine::drain_for_shutdown(std::chrono::milliseconds timeout) {
    return impl_->drain_for_shutdown(timeout);
}

void DownloadEngine::pause_all() {
    impl_->pause_all();
}

void DownloadEngine::resume_all() {
    impl_->resume_all();
}

void DownloadEngine::cancel_all() {
    impl_->cancel_all();
}

void DownloadEngine::wait_all() {
    impl_->wait_all();
}

void DownloadEngine::register_handler(std::unique_ptr<IProtocolHandler> handler) {
    impl_->register_handler(std::move(handler));
}

void DownloadEngine::register_protocol(
    std::unique_ptr<ITransferProtocol> protocol) {
    impl_->register_protocol(std::move(protocol));
}

void DownloadEngine::register_handler_factory(ProtocolHandlerFactory factory) {
    impl_->register_handler_factory(factory);
}

std::vector<std::string> DownloadEngine::get_supported_protocols() const {
    return impl_->get_supported_protocols();
}

bool DownloadEngine::is_url_supported(const std::string& url) const {
    return impl_->is_url_supported(url);
}

void DownloadEngine::set_capability_policy(
    std::shared_ptr<const CapabilityPolicy> policy) {
    impl_->set_capability_policy(std::move(policy));
}

std::shared_ptr<const CapabilityPolicy> DownloadEngine::capability_policy() const {
    return impl_->capability_policy();
}

CapabilityDecision DownloadEngine::query_capability(
    const CapabilityRequest& request,
    const std::set<std::string>& task_grants) const {
    return impl_->query_capability(request, task_grants);
}

void DownloadEngine::add_listener(IEventListener* listener) {
    impl_->add_listener(listener);
}

void DownloadEngine::remove_listener(IEventListener* listener) {
    impl_->remove_listener(listener);
}

void DownloadEngine::set_event_callback_executor(EventCallbackExecutor executor) {
    impl_->set_event_callback_executor(std::move(executor));
}

void DownloadEngine::drain_event_callbacks() {
    impl_->drain_event_callbacks();
}

const EngineConfig& DownloadEngine::config() const noexcept {
    return impl_->config();
}

void DownloadEngine::set_log_level(int level) {
    impl_->set_log_level(level);
}

void DownloadEngine::set_global_speed_limit(BytesPerSecond bytes_per_second) {
    impl_->set_global_speed_limit(bytes_per_second);
}

void DownloadEngine::set_max_concurrent_tasks(std::size_t max_tasks) {
    impl_->set_max_concurrent_tasks(max_tasks);
}

void DownloadEngine::set_output_factory(DownloadOutputFactory factory) {
    impl_->set_output_factory(std::move(factory));
}

void DownloadEngine::set_pull_source_provider(
    std::function<std::vector<std::string>(const std::string&)> provider) {
    impl_->set_pull_source_provider(std::move(provider));
}

void DownloadEngine::set_segment_bitmap_store(SegmentBitmapStore store) {
    impl_->set_segment_bitmap_store(std::move(store));
}

BytesPerSecond DownloadEngine::get_global_speed_limit() const {
    return impl_->get_global_speed_limit();
}

void DownloadEngine::set_global_upload_speed_limit(BytesPerSecond bytes_per_second) {
    impl_->set_global_upload_speed_limit(bytes_per_second);
}

BytesPerSecond DownloadEngine::get_global_upload_speed_limit() const {
    return impl_->get_global_upload_speed_limit();
}

std::size_t DownloadEngine::get_max_concurrent_tasks() const {
    return impl_->get_max_concurrent_tasks();
}

BytesPerSecond DownloadEngine::get_total_speed() const {
    return impl_->get_total_speed();
}

std::size_t DownloadEngine::get_active_task_count() const {
    return impl_->get_active_task_count();
}

std::size_t DownloadEngine::get_total_task_count() const {
    return impl_->get_total_task_count();
}

void DownloadEngine::set_next_task_id(TaskId id) {
    impl_->set_next_task_id(id);
}

bool DownloadEngine::adjust_task_priority(TaskId id, TaskPriority priority) {
    return impl_->adjust_task_priority(id, priority);
}

} // namespace falcon
