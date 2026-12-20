/**
 * @file qqdl_plugin.cpp
 * @brief QQ旋风 QQDL 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "qqdl_plugin.hpp"
#include "../legacy_session_bridge.hpp"
#include "../decoded_link_session.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <cctype>

#ifndef OPENSSL_IS_BORINGSSL
#include <openssl/bio.h>
#include <openssl/evp.h>
#else
#include <boringssl/bio.h>
#include <boringssl/evp.h>
#endif

namespace falcon {
namespace protocols {

namespace {

/**
 * @class QQDLDelegateListener
 * @brief 事件防火墙：屏蔽影子任务状态、透传其余事件
 *
 * 影子任务（承载解码后内层 URL 的同 id 替身）不会进 TaskManager，其状态
 * 变化不得污染真任务的状态机——真任务终态只由 QQDLHandler 收口后
 * 统一驱动；进度/文件信息/错误透传给上层监听者（影子 id = 真任务 id，
 * task_id 无需重写）。与 thunder/metalink 插件同名机制同构。
 */
class QQDLDelegateListener final : public IEventListener {
public:
    QQDLDelegateListener(TaskId task_id, IEventListener* upstream)
        : task_id_(task_id), upstream_(upstream) {}

    void on_status_changed(TaskId, TaskStatus, TaskStatus) override {
        // 吞掉：影子状态与真任务无关
    }
    void on_progress(const ProgressInfo& info) override {
        if (upstream_) upstream_->on_progress(info);
    }
    void on_error(TaskId, const std::string& message) override {
        if (upstream_) upstream_->on_error(task_id_, message);
    }
    void on_file_info(TaskId, const FileInfo& info) override {
        if (upstream_) upstream_->on_file_info(task_id_, info);
    }
    BytesPerSecond query_speed_limit(TaskId) override {
        return upstream_ ? upstream_->query_speed_limit(task_id_) : 0;
    }

private:
    TaskId task_id_;
    IEventListener* upstream_;
};

/// 解码产物必须是可本地下载的原站 URL（http/https/ftp）
bool is_supported_inner_url(const std::string& url) {
    return url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0 ||
           url.rfind("ftp://", 0) == 0;
}

/// 剥除内层 QQDL:// 包装前缀（真实生成器存在大小写变体）
std::string strip_inner_qqdl_prefix(std::string url) {
    static constexpr const char* kPrefix = "qqdl://";
    if (url.size() < 7) {
        return url;
    }
    for (size_t i = 0; i < 7; ++i) {
        if (std::tolower(static_cast<unsigned char>(url[i])) != kPrefix[i]) {
            return url;
        }
    }
    return url.substr(7);
}

}  // namespace

//==============================================================================
// QQDLHandler 实现
//==============================================================================

QQDLHandler::QQDLHandler() {
    FALCON_LOG_INFO("QQDL handler initialized");
}

QQDLHandler::~QQDLHandler() {
    // 停止所有活动任务。join 一律放到锁外：下载线程退出前还要抢
    // tasksMutex_ 摘除自身，持锁等待即互等死锁。
    std::vector<std::shared_ptr<TaskContext>> pending;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        for (auto& pair : activeTasks_) {
            if (pair.second->running.load()) {
                pair.second->cancelled.store(true);
                pair.second->running.store(false);
                pending.push_back(pair.second);
            }
        }
        activeTasks_.clear();
    }
    for (auto& ctx : pending) {
        // 转发取消到底层，否则 join 会一直等到下载自己跑完
        {
            std::lock_guard<std::mutex> slock(ctx->shadowMutex);
            if (ctx->target && ctx->shadow) {
                ctx->target->cancel(ctx->shadow);
            }
        }
        if (ctx->downloadThread.joinable()) {
            ctx->downloadThread.join();
        }
    }
}

std::vector<std::string> QQDLHandler::supported_schemes() const {
    return {"qqlink", "qqdl"};
}

bool QQDLHandler::can_handle(const std::string& url) const {
    return url.find("qqlink://") == 0 || url.find("qqdl://") == 0;
}

std::unique_ptr<TransferSession> QQDLHandler::create_session(
    const TransferSessionParameters& parameters) {
    return detail::create_decoded_link_session(
        parameters, registry_, [this](const std::string& url) { return parseQQUrl(url); });
}

FileInfo QQDLHandler::get_file_info(const std::string& url,
                                    const DownloadOptions& /*options*/) {
    FileInfo info;
    info.url = url;
    info.supports_resume = true;

    try {
        std::string originalUrl = parseQQUrl(url);
        info.filename = "download";
        info.total_size = 0;
    } catch (const UnsupportedProtocolException&) {
        // 「服务不可用」这类具体诊断原样上报，不折损成笼统的 Invalid URL
        throw;
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to parse QQDL URL: {}", e.what());
        throw InvalidURLException("Invalid QQDL URL: " + url);
    }

    return info;
}

void QQDLHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    try {
        std::string originalUrl = parseQQUrl(task->url());

        FALCON_LOG_INFO("Starting QQDL download, resolved to: {}", originalUrl);

        auto ctx = std::make_shared<TaskContext>();
        ctx->task = task;
        ctx->listener = listener;
        ctx->decodedUrl = originalUrl;
        ctx->running.store(true);
        ctx->downloadedBytes = 0;

        {
            std::lock_guard<std::mutex> lock(tasksMutex_);
            activeTasks_[task->id()] = ctx;
        }

        ctx->downloadThread = std::thread([this, ctx]() {
            downloadThreadMain(ctx);
        });

        task->mark_started();

    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to start QQDL download: {}", e.what());
        task->set_error(e.what());
        throw;
    }
}

void QQDLHandler::pause(DownloadTask::Ptr task) {
    std::shared_ptr<DownloadTask> shadow;
    IProtocolHandler* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it == activeTasks_.end()) return;
        it->second->paused.store(true);
        // 加锁序：tasksMutex_ → shadowMutex_（全插件保持一致）
        std::lock_guard<std::mutex> slock(it->second->shadowMutex);
        shadow = it->second->shadow;
        target = it->second->target;
    }
    // 暂停必须落到底层数据流上，否则包装任务「暂停」而内层仍在跑
    if (target && shadow) {
        target->pause(shadow);
    }
    FALCON_LOG_DEBUG("QQDL download paused: {}", task->id());
}

void QQDLHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
    std::shared_ptr<DownloadTask> shadow;
    IProtocolHandler* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it == activeTasks_.end()) return;
        it->second->paused.store(false);
        it->second->listener = listener;
        std::lock_guard<std::mutex> slock(it->second->shadowMutex);
        shadow = it->second->shadow;
        target = it->second->target;
    }
    if (target && shadow) {
        target->resume(shadow, listener);
    }
    FALCON_LOG_DEBUG("QQDL download resumed: {}", task->id());
}

void QQDLHandler::cancel(DownloadTask::Ptr task) {
    std::shared_ptr<TaskContext> ctx;
    std::shared_ptr<DownloadTask> shadow;
    IProtocolHandler* target = nullptr;
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        auto it = activeTasks_.find(task->id());
        if (it == activeTasks_.end()) return;
        it->second->cancelled.store(true);
        it->second->running.store(false);
        ctx = it->second;
        // 先摘除再 join：线程退出时也会摘除自身，找不到即无害
        activeTasks_.erase(it);
        std::lock_guard<std::mutex> slock(ctx->shadowMutex);
        shadow = ctx->shadow;
        target = ctx->target;
    }

    // 转发取消：内层下载不摘掉，委托线程会一直阻塞到它自己跑完
    if (target && shadow) {
        target->cancel(shadow);
    }

    // join 在锁外：线程退出前还要抢 tasksMutex_，持锁等待即互等死锁
    if (ctx->downloadThread.joinable()) {
        ctx->downloadThread.join();
    }
    FALCON_LOG_INFO("QQDL download cancelled: {}", task->id());
}

//==============================================================================
// 私有方法实现
//==============================================================================

std::string QQDLHandler::parseQQUrl(const std::string& qqUrl) {
    std::regex qqRegex(R"(^(qqlink|qqdl)://(.+)$)");
    std::smatch match;

    if (!std::regex_match(qqUrl, match, qqRegex)) {
        throw InvalidURLException("Invalid QQDL URL format");
    }

    std::string encoded = match[2].str();
    return decodeQQUrl(encoded);
}

std::string QQDLHandler::decodeQQUrl(const std::string& encoded) {
    // QQ旋风链接两种形态：
    // 1. 竖线分隔的 GID 形态：qqlink://GID|字段|...（离线下载格式）
    // 2. Base64 直链：qqdl://base64(原站 URL)，部分生成器在内层再包
    //    一层 QQDL:// 前缀

    // GID 形态：逐字段找原站 URL；找不到说明只剩需要腾讯服务端解析的
    // 离线 GID——服务已停运，如实报不可用，不再静默解出空值
    if (encoded.find('|') != std::string::npos) {
        std::istringstream iss(encoded);
        std::string field;
        while (std::getline(iss, field, '|')) {
            if (is_supported_inner_url(field)) {
                return field;
            }
        }
        throw UnsupportedProtocolException(
            "QQDL GID link has no original-site URL; the QQ offline "
            "resolver service is unavailable");
    }

    // Base64 形态
    std::string decoded;
    try {
        decoded = base64_decode(encoded);
    } catch (const std::exception& e) {
        throw InvalidURLException("Failed to decode QQDL URL: " + std::string(e.what()));
    }

    decoded = strip_inner_qqdl_prefix(std::move(decoded));
    if (is_supported_inner_url(decoded)) {
        // 原样返回：query 参数逐字节保留（签名 URL 不得再编码）
        return decoded;
    }

    throw InvalidURLException("Cannot extract supported URL from decoded data");
}

std::string QQDLHandler::base64_decode(const std::string& encoded) {
    size_t len = encoded.size();
    size_t padding = 0;

    if (len > 0 && encoded[len - 1] == '=') {
        padding++;
        if (len > 1 && encoded[len - 2] == '=') {
            padding++;
        }
    }

    size_t decoded_len = (len * 3) / 4 - padding;
    std::string decoded;
    decoded.resize(decoded_len);

    BIO* bio = BIO_new_mem_buf(encoded.c_str(), static_cast<int>(encoded.size()));
    BIO* b64 = BIO_new(BIO_f_base64());

    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    bio = BIO_push(b64, bio);

    int actual_len = BIO_read(bio, &decoded[0], static_cast<int>(encoded.size()));

    BIO_free_all(bio);

    if (actual_len <= 0) {
        throw std::runtime_error("Base64 decode failed");
    }

    decoded.resize(static_cast<size_t>(actual_len));
    return decoded;
}

void QQDLHandler::downloadThreadMain(std::shared_ptr<TaskContext> ctx) {
    FALCON_LOG_DEBUG("QQDL download thread started for: {}", ctx->decodedUrl);

    // 委托给实际协议处理器下载
    delegateDownload(ctx);

    // 收口：本线程无人 join（正常完成路径），TaskContext 析构时销毁
    // joinable 的 std::thread 会触发 std::terminate——退出前先 detach。
    // 放在抢锁之前：摘除自身要 tasksMutex_，而 cancel()/析构若在持锁时
    // join 本线程就会互等。
    if (ctx->downloadThread.joinable()) {
        ctx->downloadThread.detach();
    }

    // 清理
    {
        std::lock_guard<std::mutex> lock(tasksMutex_);
        activeTasks_.erase(ctx->task->id());
    }

    FALCON_LOG_DEBUG("QQDL download thread ended");
}

void QQDLHandler::delegateDownload(std::shared_ptr<TaskContext> ctx) {
    IProtocolHandler* targetHandler = nullptr;
    {
        std::lock_guard<std::mutex> lock(registryMutex_);
        if (!registry_) {
            FALCON_LOG_ERROR("ProtocolRegistry not set for QQDL handler");
            ctx->task->set_error("ProtocolRegistry not available");
            return;
        }
        targetHandler = registry_->get_handler_for_url(ctx->decodedUrl);
    }

    if (!targetHandler) {
        FALCON_LOG_ERROR("No handler found for decoded URL: {}", ctx->decodedUrl);
        ctx->task->set_error("No handler for decoded URL: " + ctx->decodedUrl);
        return;
    }

    FALCON_LOG_INFO("Delegating QQDL download to {} handler for: {}",
                   targetHandler->protocol_name(), ctx->decodedUrl);

    // 影子任务：同一任务 id / 同一 options / 同一落盘路径，仅 URL 换成解码后的
    // 内层直链。底层处理器一律读 task->url()，把包装链接原样递下去只会得到
    // "Invalid URL: qqdl://..."；thunder/metalink 的委托走的就是这套形态。
    auto shadow = std::make_shared<DownloadTask>(
        ctx->task->id(), ctx->decodedUrl, ctx->task->options());
    shadow->set_output_path(ctx->task->output_path());

    // 防火墙：内层 on_status_changed 属内层语义，不能打到包装任务上；
    // 进度/错误/文件信息按原 task id 转发给上层监听者。
    QQDLDelegateListener firewall(ctx->task->id(), ctx->listener);
    shadow->set_listener(&firewall);
    {
        std::lock_guard<std::mutex> lock(ctx->shadowMutex);
        ctx->shadow = shadow;
        ctx->target = targetHandler;
    }

    try {
        detail::run_legacy_session(targetHandler, shadow);
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Delegated download failed: {}", e.what());
        ctx->task->set_error(e.what());
        ctx->task->set_status(TaskStatus::Failed);
    }

    const auto shadowStatus = shadow->status();
    {
        std::lock_guard<std::mutex> lock(ctx->shadowMutex);
        ctx->shadow.reset();
        ctx->target = nullptr;
    }

    // pause/cancel 可能在下载期间翻转了父任务状态：不覆盖终态
    if (ctx->task->status() == TaskStatus::Paused ||
        ctx->task->status() == TaskStatus::Cancelled) {
        return;
    }
    if (shadowStatus == TaskStatus::Completed) {
        if (ctx->task->status() != TaskStatus::Completed) {
            ctx->task->set_status(TaskStatus::Completed);
        }
        return;
    }
    if (shadowStatus == TaskStatus::Failed ||
        shadowStatus == TaskStatus::Cancelled) {
        if (ctx->task->error_message().empty() &&
            !shadow->error_message().empty()) {
            ctx->task->set_error(shadow->error_message());
        }
        if (ctx->task->status() != TaskStatus::Failed &&
            ctx->task->status() != TaskStatus::Cancelled) {
            ctx->task->set_status(TaskStatus::Failed);
        }
    }
}

//==============================================================================
// Factory function
//==============================================================================

std::unique_ptr<IProtocolHandler> create_qqdl_handler() {
    return std::make_unique<QQDLHandler>();
}

} // namespace protocols
} // namespace falcon
