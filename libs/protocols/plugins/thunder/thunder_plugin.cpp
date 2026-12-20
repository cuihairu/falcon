/**
 * @file thunder_plugin.cpp
 * @brief 迅雷 Thunder 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "thunder_plugin.hpp"
#include "../legacy_session_bridge.hpp"
#include "../decoded_link_session.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
#include <vector>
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
 * @class ThunderDelegateListener
 * @brief 事件防火墙：屏蔽影子任务状态、透传其余事件
 *
 * 影子任务（承载解码后内层 URL 的同 id 替身）不会进 TaskManager，其状态
 * 变化不得污染真任务的状态机——真任务终态只由 ThunderHandler 收口后
 * 统一驱动；进度/文件信息/错误透传给上层监听者（影子 id = 真任务 id，
 * task_id 无需重写）。与 metalink 插件同名机制同构。
 */
class ThunderDelegateListener final : public IEventListener {
public:
    ThunderDelegateListener(TaskId task_id, IEventListener* upstream)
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

}  // namespace

//==============================================================================
// ThunderHandler 实现
//==============================================================================

ThunderHandler::ThunderHandler() {
    FALCON_LOG_INFO("Thunder handler initialized");
}

ThunderHandler::~ThunderHandler() {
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

std::vector<std::string> ThunderHandler::supported_schemes() const {
    return {"thunder", "thunderxl"};
}

bool ThunderHandler::can_handle(const std::string& url) const {
    return url.find("thunder://") == 0 || url.find("thunderxl://") == 0;
}

std::unique_ptr<TransferSession> ThunderHandler::create_session(
    const TransferSessionParameters& parameters) {
    return detail::create_decoded_link_session(
        parameters, registry_, [this](const std::string& url) { return parseThunderUrl(url); });
}

FileInfo ThunderHandler::get_file_info(const std::string& url,
                                        const DownloadOptions& /*options*/) {
    FileInfo info;
    info.url = url;
    info.supports_resume = true;

    try {
        std::string originalUrl = parseThunderUrl(url);
        info.filename = "download";  // 无法从迅雷链接直接获取文件名
        info.total_size = 0;  // 需要实际请求才能获取大小
    } catch (const UnsupportedProtocolException&) {
        // XL 复杂私有载荷：保型上抛，未支持原因不被吞成 Invalid URL
        // （todo LINK-002 验收「复杂私有载荷返回明确的未支持原因」）
        throw;
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to parse thunder URL: {}", e.what());
        throw InvalidURLException("Invalid thunder URL: " + url);
    }

    return info;
}

void ThunderHandler::download(DownloadTask::Ptr task, IEventListener* listener) {
    try {
        // 解析迅雷链接
        std::string originalUrl = parseThunderUrl(task->url());

        FALCON_LOG_INFO("Starting thunder download, resolved to: {}", originalUrl);

        // 创建任务上下文
        auto ctx = std::make_shared<TaskContext>();
        ctx->task = task;
        ctx->listener = listener;
        ctx->decodedUrl = originalUrl;
        ctx->running.store(true);
        ctx->downloadedBytes = 0;

        // 保存任务上下文
        {
            std::lock_guard<std::mutex> lock(tasksMutex_);
            activeTasks_[task->id()] = ctx;
        }

        // 启动下载线程
        ctx->downloadThread = std::thread([this, ctx]() {
            downloadThreadMain(ctx);
        });

        // 标记任务开始
        task->mark_started();

    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to start thunder download: {}", e.what());
        task->set_error(e.what());
        throw;
    }
}

void ThunderHandler::pause(DownloadTask::Ptr task) {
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
    FALCON_LOG_DEBUG("Thunder download paused: {}", task->id());
}

void ThunderHandler::resume(DownloadTask::Ptr task, IEventListener* listener) {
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
    FALCON_LOG_DEBUG("Thunder download resumed: {}", task->id());
}

void ThunderHandler::cancel(DownloadTask::Ptr task) {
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
    FALCON_LOG_INFO("Thunder download cancelled: {}", task->id());
}

//==============================================================================
// 私有方法实现
//==============================================================================

std::string ThunderHandler::parseThunderUrl(const std::string& thunderUrl) {
    std::regex thunderRegex(R"(^(thunder|thunderxl)://(.+)$)");
    std::smatch match;

    if (!std::regex_match(thunderUrl, match, thunderRegex)) {
        throw InvalidURLException("Invalid thunder URL format");
    }

    std::string protocol = match[1].str();
    std::string encoded = match[2].str();

    if (protocol == "thunder") {
        return decodeClassicThunder(encoded);
    } else if (protocol == "thunderxl") {
        return decodeThunderXL(encoded);
    }

    throw InvalidURLException("Unknown thunder protocol: " + protocol);
}

std::string ThunderHandler::decodeClassicThunder(const std::string& encoded) {
    // 经典迅雷链接格式：thunder://[Base64编码后的URL]
    // Base64内容通常是：AA[原始URL]ZZ

    // Base64解码
    std::string decoded;
    try {
        decoded = base64_decode(encoded);
    } catch (const std::exception& e) {
        throw InvalidURLException("Failed to decode Base64: " + std::string(e.what()));
    }

    // 检查并移除 AA 和 ZZ 标记
    if (decoded.size() < 2) {
        throw InvalidURLException("Invalid decoded data length");
    }

    // 移除开头的 AA
    if (decoded.substr(0, 2) == "AA") {
        decoded = decoded.substr(2);
    }

    // 移除结尾的 ZZ
    if (decoded.size() >= 2 && decoded.substr(decoded.size() - 2) == "ZZ") {
        decoded = decoded.substr(0, decoded.size() - 2);
    }

    if (decoded.empty()) {
        throw InvalidURLException("Empty URL after decoding");
    }

    if (!isValidUrl(decoded)) {
        throw InvalidURLException("Invalid decoded URL: " + decoded);
    }

    return decoded;
}

std::string ThunderHandler::decodeThunderXL(const std::string& encoded) {
    // thunderxl 只支持「内嵌受支持原站直链」的两种形态（LINK-002）：
    //   1) base64(原站直链)                  —— 简单形态
    //   2) base64("AA" + 原站直链 + "ZZ")    —— 经典信封被 xl 复用的形态
    // 厂商资源 ID、云盘、会员加速等私有载荷不猜、不静默失败：以明确的
    // UnsupportedProtocolException 上报「未支持」，与「URL 格式错误」
    // 区分开（后者才是 InvalidURLException）。
    std::string decoded;
    try {
        decoded = base64_decode(encoded);
    } catch (const std::exception& e) {
        // Base64 本身解不开 = 链接格式错误，不是「不支持的私有载荷」
        throw InvalidURLException("Failed to decode thunder XL Base64: " +
                                  std::string(e.what()));
    }

    std::string candidate = decoded;
    if (candidate.size() >= 4 && candidate.compare(0, 2, "AA") == 0 &&
        candidate.compare(candidate.size() - 2, 2, "ZZ") == 0) {
        candidate = candidate.substr(2, candidate.size() - 4);
    }

    if (candidate.find("http://") == 0 || candidate.find("https://") == 0 ||
        candidate.find("ftp://") == 0 || candidate.find("magnet:") == 0) {
        return candidate;
    }

    throw UnsupportedProtocolException(
        "thunderxl private payload (only a direct URL or an AA..ZZ-wrapped "
        "URL is supported)");
}

bool ThunderHandler::isValidUrl(const std::string& url) {
    // 简单的URL验证
    std::regex urlRegex(R"(^(https?|ftp|magnet|ed2k)://[^\s/$.?#].[^\s]*$)");
    return std::regex_match(url, urlRegex);
}

std::string ThunderHandler::base64_decode(const std::string& encoded) {
    // 计算解码后的长度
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

    // 使用 OpenSSL 进行 Base64 解码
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

void ThunderHandler::downloadThreadMain(std::shared_ptr<TaskContext> ctx) {
    FALCON_LOG_DEBUG("Thunder download thread started for: {}", ctx->decodedUrl);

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

    FALCON_LOG_DEBUG("Thunder download thread ended");
}

void ThunderHandler::delegateDownload(std::shared_ptr<TaskContext> ctx) {
    IProtocolHandler* targetHandler = nullptr;
    {
        std::lock_guard<std::mutex> lock(registryMutex_);
        if (!registry_) {
            FALCON_LOG_ERROR("ProtocolRegistry not set for Thunder handler");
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

    FALCON_LOG_INFO("Delegating Thunder download to {} handler for: {}",
                   targetHandler->protocol_name(), ctx->decodedUrl);

    // 影子任务：同一任务 id / 同一 options / 同一落盘路径，仅 URL 换成解码后的
    // 内层直链。底层处理器一律读 task->url()，把包装链接原样递下去只会得到
    // "Invalid URL: thunder://..."；metalink 的委托走的就是这套形态。
    auto shadow = std::make_shared<DownloadTask>(
        ctx->task->id(), ctx->decodedUrl, ctx->task->options());
    shadow->set_output_path(ctx->task->output_path());

    // 防火墙：内层 on_status_changed 属内层语义，不能打到包装任务上；
    // 进度/错误/文件信息按原 task id 转发给上层监听者。
    ThunderDelegateListener firewall(ctx->task->id(), ctx->listener);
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

std::unique_ptr<IProtocolHandler> create_thunder_handler() {
    return std::make_unique<ThunderHandler>();
}

} // namespace protocols
} // namespace falcon
