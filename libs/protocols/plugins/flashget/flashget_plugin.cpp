/**
 * @file flashget_plugin.cpp
 * @brief 快车 FlashGet 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "flashget_plugin.hpp"
#include "../legacy_session_bridge.hpp"
#include "../decoded_link_session.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
#include <chrono>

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
 * @class FlashGetDelegateListener
 * @brief 事件防火墙：屏蔽影子任务状态、透传其余事件
 *
 * 影子任务（承载解码后内层 URL 的同 id 替身）不会进 TaskManager，其状态
 * 变化不得污染真任务的状态机——真任务终态只由 FlashGetHandler 收口后
 * 统一驱动；进度/文件信息/错误透传给上层监听者（影子 id = 真任务 id，
 * task_id 无需重写）。与 thunder/metalink 插件同名机制同构。
 */
class FlashGetDelegateListener final : public IEventListener {
public:
    FlashGetDelegateListener(TaskId task_id, IEventListener* upstream)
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

/// 解码产物必须是可本地下载的原站 URL（http/https/ftp），其余明确拒绝
std::string require_supported_url(const std::string& url) {
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0 ||
        url.rfind("ftp://", 0) == 0) {
        return url;
    }
    // 只带片段入消息，防超长垃圾载荷刷爆日志
    constexpr size_t kPreview = 64;
    const std::string preview =
        url.substr(0, kPreview) + (url.size() > kPreview ? "..." : "");
    throw InvalidURLException(
        "FlashGet payload does not contain a supported URL: " + preview);
}

/// 剥除成对的 [FLASHGET] 标记（真实快车格式：base64("[FLASHGET]"+url+"[FLASHGET]")）
std::string strip_flashget_markers(std::string decoded) {
    static constexpr const char* kMarker = "[FLASHGET]";
    constexpr size_t kMarkerLen = 10;
    if (decoded.rfind(kMarker, 0) == 0) {
        decoded = decoded.substr(kMarkerLen);
    }
    const size_t size = decoded.size();
    if (size >= kMarkerLen &&
        decoded.compare(size - kMarkerLen, kMarkerLen, kMarker) == 0) {
        decoded = decoded.substr(0, size - kMarkerLen);
    }
    return decoded;
}

}  // namespace

//==============================================================================
// FlashGetHandler 实现
//==============================================================================

FlashGetHandler::FlashGetHandler() {
    FALCON_LOG_INFO("FlashGet handler initialized");
}

FlashGetHandler::~FlashGetHandler() {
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

std::vector<std::string> FlashGetHandler::supported_schemes() const {
    return {"flashget", "fg"};
}

bool FlashGetHandler::can_handle(const std::string& url) const {
    return url.find("flashget://") == 0 || url.find("fg://") == 0;
}

std::unique_ptr<TransferSession> FlashGetHandler::create_session(
    const TransferSessionParameters& parameters) {
    return detail::create_decoded_link_session(
        parameters, registry_, [this](const std::string& url) { return parseFlashGetUrl(url); });
}

FileInfo FlashGetHandler::get_file_info(const std::string& url,
                                        const DownloadOptions& /*options*/) {
    FileInfo info;
    info.url = url;
    info.supports_resume = true;

    try {
        std::string originalUrl = parseFlashGetUrl(url);
        info.filename = "download";
        info.total_size = 0;
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to parse FlashGet URL: {}", e.what());
        throw InvalidURLException("Invalid FlashGet URL: " + url);
    }

    return info;
}

void FlashGetHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    try {
        std::string originalUrl = parseFlashGetUrl(task->url());

        FALCON_LOG_INFO("Starting FlashGet download, resolved to: {}", originalUrl);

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
        FALCON_LOG_ERROR("Failed to start FlashGet download: {}", e.what());
        task->set_error(e.what());
        throw;
    }
}

void FlashGetHandler::pause(DownloadTask::Ptr task) {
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
    FALCON_LOG_DEBUG("FlashGet download paused: {}", task->id());
}

void FlashGetHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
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
    FALCON_LOG_DEBUG("FlashGet download resumed: {}", task->id());
}

void FlashGetHandler::cancel(DownloadTask::Ptr task) {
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
    FALCON_LOG_INFO("FlashGet download cancelled: {}", task->id());
}

//==============================================================================
// 私有方法实现
//==============================================================================

std::string FlashGetHandler::parseFlashGetUrl(const std::string& flashgetUrl) {
    std::regex flashgetRegex(R"(^(flashget|fg)://(.+)$)");
    std::smatch match;

    if (!std::regex_match(flashgetUrl, match, flashgetRegex)) {
        throw InvalidURLException("Invalid FlashGet URL format");
    }

    std::string protocol = match[1].str();
    std::string encoded = match[2].str();

    // 如果是短格式 fg://，载荷就是 URL 本身（仅做 URL 解码）
    if (protocol == "fg") {
        return require_supported_url(urlDecode(encoded));
    }

    // 处理引用页面参数
    size_t refPos = encoded.find("&ref=");
    if (refPos != std::string::npos) {
        encoded = encoded.substr(0, refPos);
    }

    return decodeFlashGetUrl(encoded);
}

std::string FlashGetHandler::decodeFlashGetUrl(const std::string& encoded) {
    // 尝试直接解码（如果URL没有编码）
    if (encoded.find("://") != std::string::npos) {
        return require_supported_url(urlDecode(encoded));
    }

    // 尝试Base64解码（真实快车格式带成对 [FLASHGET] 标记）
    try {
        std::string decoded = strip_flashget_markers(base64_decode(encoded));
        return require_supported_url(urlDecode(std::move(decoded)));

    } catch (const InvalidURLException&) {
        // 解码成功但不是受支持 URL：按具体原因拒绝，不走回退
        throw;
    } catch (const std::exception& e) {
        // Base64解码失败，尝试直接URL解码（明文 %XX 形态）
        try {
            return require_supported_url(urlDecode(encoded));
        } catch (...) {
            throw InvalidURLException("Failed to decode FlashGet URL");
        }
    }
}

std::string FlashGetHandler::urlDecode(const std::string& encoded) {
    std::string decoded;
    for (size_t i = 0; i < encoded.length(); ++i) {
        if (encoded[i] == '%' && i + 2 < encoded.length()) {
            int hex;
            std::istringstream iss(encoded.substr(i + 1, 2));
            if (iss >> std::hex >> hex) {
                decoded += static_cast<char>(hex);
                i += 2;
            } else {
                decoded += encoded[i];
            }
        } else {
            // '+' 保留字面值：签名 query 里的 + 必须原样到达源（下载
            // URL 不是表单数据，快车载荷中的 + 本就是字面加号）
            decoded += encoded[i];
        }
    }
    return decoded;
}

std::string FlashGetHandler::base64_decode(const std::string& encoded) {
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

void FlashGetHandler::downloadThreadMain(std::shared_ptr<TaskContext> ctx) {
    FALCON_LOG_DEBUG("FlashGet download thread started for: {}", ctx->decodedUrl);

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

    FALCON_LOG_DEBUG("FlashGet download thread ended");
}

void FlashGetHandler::delegateDownload(std::shared_ptr<TaskContext> ctx) {
    IProtocolHandler* targetHandler = nullptr;
    {
        std::lock_guard<std::mutex> lock(registryMutex_);
        if (!registry_) {
            FALCON_LOG_ERROR("ProtocolRegistry not set for FlashGet handler");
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

    FALCON_LOG_INFO("Delegating FlashGet download to {} handler for: {}",
                   targetHandler->protocol_name(), ctx->decodedUrl);

    // 影子任务：同一任务 id / 同一 options / 同一落盘路径，仅 URL 换成解码后的
    // 内层直链。底层处理器一律读 task->url()，把包装链接原样递下去只会得到
    // "Invalid URL: flashget://..."；thunder/metalink 的委托走的就是这套形态。
    auto shadow = std::make_shared<DownloadTask>(
        ctx->task->id(), ctx->decodedUrl, ctx->task->options());
    shadow->set_output_path(ctx->task->output_path());

    // 防火墙：内层 on_status_changed 属内层语义，不能打到包装任务上；
    // 进度/错误/文件信息按原 task id 转发给上层监听者。
    FlashGetDelegateListener firewall(ctx->task->id(), ctx->listener);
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

std::unique_ptr<IProtocolHandler> create_flashget_handler() {
    return std::make_unique<FlashGetHandler>();
}

} // namespace protocols
} // namespace falcon
