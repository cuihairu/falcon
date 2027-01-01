/**
 * @file thunder_plugin.cpp
 * @brief 迅雷 Thunder 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "thunder_plugin.hpp"
#include "../decoded_link_session.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
#include <vector>
#include <chrono>
#include <limits>

#ifndef OPENSSL_IS_BORINGSSL
#include <openssl/bio.h>
#include <openssl/evp.h>
#else
#include <boringssl/bio.h>
#include <boringssl/evp.h>
#endif

namespace falcon {
namespace protocols {

//==============================================================================
// ThunderHandler 实现
//==============================================================================

ThunderHandler::ThunderHandler() {
    FALCON_LOG_INFO("Thunder handler initialized");
}

ThunderHandler::~ThunderHandler() = default;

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

void ThunderHandler::download(DownloadTask::Ptr, IEventListener*) {
    // DLC-104b：旧影子任务转发分支已删除；残留调用显式失败且不创建任务。
    throw UnsupportedProtocolException(
        "Thunder legacy download entry removed; use create_session");
}

void ThunderHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void ThunderHandler::resume(DownloadTask::Ptr, IEventListener*) {
    // 会话按代次重建恢复，旧 resume 转发目标已移除（见 104i 收口控制面）
}

void ThunderHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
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
    // Base64 output is never larger than the encoded input, but OpenSSL's
    // lenient decoder can emit more bytes than (len * 3) / 4 - padding for
    // inputs whose length is not a multiple of 4. Size the buffer by the
    // input length so BIO_read cannot write past it.
    if (encoded.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        throw std::runtime_error("Base64 input too large");
    }
    std::string decoded(encoded.size(), '\0');

    // 使用 OpenSSL 进行 Base64 解码
    BIO* bio = BIO_new_mem_buf(encoded.c_str(), static_cast<int>(encoded.size()));
    BIO* b64 = BIO_new(BIO_f_base64());

    BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
    bio = BIO_push(b64, bio);

    int actual_len = BIO_read(bio, &decoded[0], static_cast<int>(decoded.size()));

    BIO_free_all(bio);

    if (actual_len <= 0) {
        throw std::runtime_error("Base64 decode failed");
    }

    decoded.resize(static_cast<size_t>(actual_len));
    return decoded;
}

//==============================================================================
// Factory function
//==============================================================================

std::unique_ptr<IProtocolHandler> create_thunder_handler() {
    return std::make_unique<ThunderHandler>();
}

} // namespace protocols
} // namespace falcon
