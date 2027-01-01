/**
 * @file qqdl_plugin.cpp
 * @brief QQ旋风 QQDL 协议插件实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "qqdl_plugin.hpp"
#include "../decoded_link_session.hpp"
#include <falcon/logger.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <regex>
#include <sstream>
#include <iomanip>
#include <chrono>
#include <limits>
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

QQDLHandler::~QQDLHandler() = default;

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
    (void)listener;
    // invalid links rejected at parse stage with reason set on task error (invalid links issue no requests);
    // valid links also avoid legacy shadow task body, explicitly pointing to create_session.
    try {
        (void)parseQQUrl(task->url());
    } catch (const std::exception& e) {
        if (task) task->set_error(e.what());
        throw;
    }
    const std::string msg =
        "QQDL legacy download entry removed; use create_session";
    if (task) task->set_error(msg);
    throw UnsupportedProtocolException(msg);
}

void QQDLHandler::pause(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Paused);
}

void QQDLHandler::resume(DownloadTask::Ptr, IEventListener*) {
    // session rebuilt and resumed per generation (see 104i control-plane closeout)
}

void QQDLHandler::cancel(DownloadTask::Ptr task) {
    if (!task) return;
    task->set_status(TaskStatus::Cancelled);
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

std::unique_ptr<IProtocolHandler> create_qqdl_handler() {
    return std::make_unique<QQDLHandler>();
}

} // namespace protocols
} // namespace falcon
