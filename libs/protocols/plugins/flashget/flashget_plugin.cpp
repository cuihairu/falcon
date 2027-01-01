/**
 * @file flashget_plugin.cpp
 * @brief 快车 FlashGet 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "flashget_plugin.hpp"
#include "../decoded_link_session.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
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

namespace {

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

FlashGetHandler::~FlashGetHandler() = default;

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

void FlashGetHandler::download(DownloadTask::Ptr, IEventListener*) {
    throw UnsupportedProtocolException(
        "FlashGet legacy download entry removed; use create_session");
}

void FlashGetHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void FlashGetHandler::resume(DownloadTask::Ptr, IEventListener*) {
    // session rebuilt and resumed per generation (see 104i control-plane closeout)
}

void FlashGetHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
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
    // Base64 output is never larger than the encoded input, but OpenSSL's
    // lenient decoder can emit more bytes than (len * 3) / 4 - padding for
    // inputs whose length is not a multiple of 4. Size the buffer by the
    // input length so BIO_read cannot write past it.
    if (encoded.size() > static_cast<size_t>(std::numeric_limits<int>::max())) {
        throw std::runtime_error("Base64 input too large");
    }
    std::string decoded(encoded.size(), '\0');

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

std::unique_ptr<IProtocolHandler> create_flashget_handler() {
    return std::make_unique<FlashGetHandler>();
}

} // namespace protocols
} // namespace falcon
