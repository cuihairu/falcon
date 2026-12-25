/**
 * @file cloud_storage_plugin.cpp
 * @brief 网盘插件具体实现（从 libs/drives 搬迁）
 *
 * 第三方依赖（仅 nlohmann_json）只存在于本插件 so 中；
 * HTTP 统一走宿主注入的 falcon_host_api，不再自带网络栈。
 */
#include <falcon/abi/marshal.hpp>
#include <falcon/drives/cloud_storage_plugin.hpp>
#include <falcon/logger.hpp>
#ifdef HAVE_NLOHMANN_JSON
#include <nlohmann/json.hpp>
using json = nlohmann::json;
#else
struct json {
    json() = default;
    json(const std::string&) {}
    json(const std::initializer_list<std::pair<std::string, std::string>>&) {}
    std::string dump() const { return "{}"; }
    template<typename T> bool contains(const T&) const { return false; }
    template<typename T> T get() const { return T{}; }
    static json parse(const std::string&) { return json{}; }
    json& operator[](const std::string&) { return *this; }
    const json& operator[](const std::string&) const { return *this; }
};
#endif
#include <algorithm>
#include <map>
#include <memory>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

namespace falcon {

namespace {

/** 由 falcon_plugin_set_host 注入；生命周期归宿主，插件只读取。 */
const falcon_host_api*& host_api_slot() {
    static const falcon_host_api* api = nullptr;
    return api;
}

std::vector<falcon_http_header> to_http_headers(
    const std::map<std::string, std::string>& headers) {
    std::vector<falcon_http_header> out;
    out.reserve(headers.size());
    for (const auto& entry : headers) {
        falcon_http_header header{};
        header.name = abi::view(entry.first);
        header.value = abi::view(entry.second);
        out.push_back(header);
    }
    return out;
}

std::string url_encode(const std::string& value) {
    static constexpr char hex[] = "0123456789ABCDEF";
    std::string encoded;
    encoded.reserve(value.size());
    for (const unsigned char ch : value) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') ||
            (ch >= '0' && ch <= '9') || ch == '-' || ch == '_' ||
            ch == '.' || ch == '~') {
            encoded.push_back(static_cast<char>(ch));
        } else {
            encoded.push_back('%');
            encoded.push_back(hex[ch >> 4]);
            encoded.push_back(hex[ch & 0x0F]);
        }
    }
    return encoded;
}

std::string base64url_encode(const std::string& value) {
    static constexpr char alphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string encoded;
    for (size_t index = 0; index < value.size(); index += 3) {
        const uint32_t a = static_cast<unsigned char>(value[index]);
        const uint32_t b = index + 1 < value.size() ? static_cast<unsigned char>(value[index + 1]) : 0;
        const uint32_t c = index + 2 < value.size() ? static_cast<unsigned char>(value[index + 2]) : 0;
        const uint32_t block = (a << 16) | (b << 8) | c;
        encoded.push_back(alphabet[(block >> 18) & 0x3F]);
        encoded.push_back(alphabet[(block >> 12) & 0x3F]);
        if (index + 1 < value.size()) encoded.push_back(alphabet[(block >> 6) & 0x3F]);
        if (index + 2 < value.size()) encoded.push_back(alphabet[block & 0x3F]);
    }
    for (char& ch : encoded) {
        if (ch == '+') ch = '-';
        if (ch == '/') ch = '_';
    }
    return encoded;
}

} // namespace

void set_cloud_host_api(const falcon_host_api* host) {
    host_api_slot() = host;
}

const falcon_host_api* cloud_host_api() {
    return host_api_slot();
}

// 基础HTTP客户端：所有请求经宿主服务表，插件内不再持有网络栈
class HttpClient {
public:
    static std::string get(const std::string& url,
                           const std::map<std::string, std::string>& headers = {},
                           int timeout = 30) {
        const falcon_host_api* host = cloud_host_api();
        if (!host || !host->http_get) return "";

        const auto header_array = to_http_headers(headers);
        falcon_http_response response{};
        host->http_get(host->host_data, abi::view(url),
                       header_array.empty() ? nullptr : header_array.data(),
                       static_cast<uint32_t>(header_array.size()),
                       timeout, &response);
        return take_body(response, host);
    }

    static std::string post(const std::string& url,
                            const std::string& data,
                            const std::map<std::string, std::string>& headers = {},
                            int timeout = 30) {
        const falcon_host_api* host = cloud_host_api();
        if (!host || !host->http_post) return "";

        const auto header_array = to_http_headers(headers);
        falcon_http_response response{};
        host->http_post(host->host_data, abi::view(url), abi::view(data),
                        header_array.empty() ? nullptr : header_array.data(),
                        static_cast<uint32_t>(header_array.size()),
                        timeout, &response);
        return take_body(response, host);
    }

private:
    /** 复制 body 后用宿主分配器释放 body/error，避免跨 CRT 释放。 */
    static std::string take_body(falcon_http_response& response,
                                 const falcon_host_api* host) {
        std::string body = abi::copy(response.body);
        if (host->deallocate) {
            if (response.body.data) {
                host->deallocate(host->host_data, const_cast<char*>(response.body.data));
            }
            if (response.error.data) {
                host->deallocate(host->host_data, const_cast<char*>(response.error.data));
            }
        }
        return body;
    }
};

// 蓝奏云插件实现
class LanzouCloudPlugin : public ICloudStoragePlugin {
public:
    std::string platform_name() const override {
        return "LanzouCloud";
    }

    CloudPlatform platform_type() const override {
        return CloudPlatform::LanzouCloud;
    }

    bool can_handle(const std::string& url) const override {
        CloudPlatform platform = CloudLinkDetector::detect_platform(url);
        return platform == CloudPlatform::LanzouCloud;
    }

    CloudExtractionResult extract_share_link(const std::string& share_url,
                                            const std::string& password = "") override {
        CloudExtractionResult result;
        result.platform_name = platform_name();
        result.platform_type = platform_type();

        // 规范化URL
        std::string normalized_url = CloudLinkDetector::normalize_url(share_url);
        std::string file_id = CloudLinkDetector::extract_file_id(normalized_url, platform_type());

        if (file_id.empty()) {
            result.error_message = "无效的蓝奏云链接";
            return result;
        }

        // 链接已识别，后续任何分支都至少标记 recognized
        result.recognized = true;

        // 获取分享页面
        std::map<std::string, std::string> headers = {
            {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"}
        };

        std::string html = HttpClient::get(normalized_url, headers);
        if (html.empty()) {
            result.error_message = "无法访问分享页面";
            return result;
        }

        // 解析文件信息
        CloudFileInfo file_info;
        file_info.id = file_id;

        // 使用正则表达式提取文件名和大小
        std::regex name_regex("\"filename\":\"([^\"]+)\"");
        std::regex size_regex("\"size\":\"([^\"]+)\"");
        std::regex time_regex("\"time\":\"([^\"]+)\"");

        std::smatch match;
        if (std::regex_search(html, match, name_regex)) {
            file_info.name = match[1].str();
        }

        if (std::regex_search(html, match, size_regex)) {
            file_info.size = parse_size(match[1].str());
        }

        // 获取下载链接
        std::regex download_regex(R"('url':\s*'([^']+)'[^']*?'pwd':\s*'([^']*)')");
        if (std::regex_search(html, match, download_regex)) {
            std::string download_url = match[1].str();
            std::string pwd = match[2].str();

            if (!pwd.empty() && !password.empty()) {
                // 需要密码验证
                json post_data = {
                    {"pwd", password}
                };
                std::string api_response = HttpClient::post(
                    normalized_url + "?ajax=1",
                    post_data.dump(),
                    {{"X-Requested-With", "XMLHttpRequest"}}
                );

                try {
                    json json_resp = json::parse(api_response);
                    if (json_resp.contains("url")) {
                        file_info.download_url = json_resp["url"].get<std::string>();
                        result.success = true;
                    } else {
                        result.error_message = "密码验证失败：服务器未返回下载链接";
                    }
                } catch (const std::exception& e) {
                    result.error_message = std::string("密码验证失败：") + e.what();
                }
            } else if (pwd.empty()) {
                file_info.download_url = download_url;
                result.success = true;
            } else {
                file_info.password = pwd;
                result.error_message = "需要提取密码";
            }
        } else {
            // 页面结构无法识别下载链接（可能页面改版或需要密码入口）
            result.error_message = "未能从分享页面提取下载链接";
        }

        // recognized=true 时始终把已抓取的元数据填入 files
        // 上层可基于 name/size 显示信息，即使 download_url 为空
        result.files.push_back(file_info);

        return result;
    }

    std::string get_download_url(const std::string& /*file_id*/,
                                const CloudDownloadOptions& /*options*/ = {}) override {
        // 实际实现需要调用API获取下载链接
        return "";
    }

    bool authenticate(const std::string& /*token*/) override {
        return true;
    }

    std::map<std::string, std::string> get_user_info() override {
        return {};
    }

    std::map<std::string, size_t> get_quota_info() override {
        return {};
    }

private:
    size_t parse_size(const std::string& size_str) {
        if (size_str.empty()) return 0;

        size_t value = 0;
        char suffix = 0;
        std::istringstream ss(size_str);
        ss >> value >> suffix;

        switch (std::toupper(suffix)) {
            case 'K': return value * 1024;
            case 'M': return value * 1024 * 1024;
            case 'G': return value * 1024 * 1024 * 1024;
            default: return value;
        }
    }
};

// 百度网盘插件实现
class BaiduNetdiskPlugin : public ICloudStoragePlugin {
public:
    std::string platform_name() const override {
        return "BaiduNetdisk";
    }

    CloudPlatform platform_type() const override {
        return CloudPlatform::BaiduNetdisk;
    }

    bool can_handle(const std::string& url) const override {
        CloudPlatform platform = CloudLinkDetector::detect_platform(url);
        return platform == CloudPlatform::BaiduNetdisk;
    }

    CloudExtractionResult extract_share_link(const std::string& share_url,
                                            const std::string& password = "") override {
        CloudExtractionResult result;
        result.platform_name = platform_name();
        result.platform_type = platform_type();

        std::string normalized_url = CloudLinkDetector::normalize_url(share_url);
        std::string file_id = CloudLinkDetector::extract_file_id(normalized_url, platform_type());

        if (file_id.empty()) {
            result.error_message = "无效的百度网盘链接";
            return result;
        }

        // 百度网盘需要通过 API 获取分享信息
        // 这里返回基础信息，实际下载需要用户在浏览器中完成
        CloudFileInfo file_info;
        file_info.id = file_id;
        file_info.share_url = normalized_url;
        file_info.password = password;

        // 尝试获取分享页面信息
        std::map<std::string, std::string> headers = {
            {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"}
        };

        std::string html = HttpClient::get(normalized_url, headers);
        if (!html.empty()) {
            // 解析页面标题获取可能的文件名
            std::regex title_regex("<title[^>]*>([^<]+)</title>");
            std::smatch match;
            if (std::regex_search(html, match, title_regex)) {
                std::string title = match[1].str();
                // 移除常见的后缀
                const size_t pos = title.find("百度网盘");
                if (pos != std::string::npos) {
                    title = title.substr(0, pos);
                }
                // 清理标题
                while (!title.empty() && (title.back() == ' ' || title.back() == '-')) {
                    title.pop_back();
                }
                if (!title.empty()) {
                    file_info.name = title;
                }
            }
        }

        // 百度网盘需要通过客户端或浏览器插件获取下载链接
        // 这里标记为已识别，但直链需进一步处理（recognized=true / success=false）
        result.files.push_back(file_info);
        result.recognized = true;
        result.success = false;
        result.error_message = "需要使用百度网盘客户端或浏览器插件获取下载链接";

        return result;
    }

    std::string get_download_url(const std::string& file_id,
                                const CloudDownloadOptions& options = {}) override {
        // 百度网盘的下载链接需要通过复杂的 API 调用获取
        // 这里返回空，表示需要使用其他方式
        (void)file_id;
        (void)options;
        return "";
    }

    bool authenticate(const std::string& token) override {
        // 百度网盘需要 BDUSS 或 access_token
        // 这里简单检查非空
        return !token.empty();
    }

    std::map<std::string, std::string> get_user_info() override {
        // 返回模拟的用户信息
        return {
            {"platform", "BaiduNetdisk"},
            {"status", "anonymous"}
        };
    }

    std::map<std::string, size_t> get_quota_info() override {
        // 返回模拟的配额信息
        return {
            {"used", 0},
            {"total", 0}  // 匿名用户无配额信息
        };
    }
};

// 阿里云盘插件实现
class AliyunDrivePlugin : public ICloudStoragePlugin {
public:
    std::string platform_name() const override {
        return "AliyunDrive";
    }

    CloudPlatform platform_type() const override {
        return CloudPlatform::AlibabaCloud;
    }

    bool can_handle(const std::string& url) const override {
        CloudPlatform platform = CloudLinkDetector::detect_platform(url);
        return platform == CloudPlatform::AlibabaCloud;
    }

    CloudExtractionResult extract_share_link(const std::string& share_url,
                                            const std::string& password = "") override {
        (void)password;  // 阿里云盘通常不需要密码
        CloudExtractionResult result;
        result.platform_name = platform_name();
        result.platform_type = platform_type();

        std::string normalized_url = CloudLinkDetector::normalize_url(share_url);
        std::string file_id = CloudLinkDetector::extract_file_id(normalized_url, platform_type());

        if (file_id.empty()) {
            result.error_message = "无效的阿里云盘链接";
            return result;
        }

        // 阿里云盘分享链接格式: https://www.alipan.com/s/xxxxx
        // 需要通过 API 获取分享信息
        CloudFileInfo file_info;
        file_info.id = file_id;
        file_info.share_url = normalized_url;

        // 尝试获取分享页面
        std::map<std::string, std::string> headers = {
            {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"}
        };

        std::string html = HttpClient::get(normalized_url, headers);
        if (!html.empty()) {
            // 尝试从页面提取文件信息
            std::regex title_regex("<title[^>]*>([^<]+)</title>");
            std::smatch match;
            if (std::regex_search(html, match, title_regex)) {
                std::string title = match[1].str();
                // 清理标题
                const size_t pos = title.find("阿里云盘");
                if (pos != std::string::npos) {
                    title = title.substr(0, pos);
                }
                while (!title.empty() && (title.back() == ' ' || title.back() == '-')) {
                    title.pop_back();
                }
                if (!title.empty()) {
                    file_info.name = title;
                }
            }
        }

        result.files.push_back(file_info);
        result.recognized = true;
        result.success = false;
        result.error_message = "需要使用阿里云盘客户端或扫码获取下载链接";

        return result;
    }

    std::string get_download_url(const std::string& file_id,
                                const CloudDownloadOptions& options = {}) override {
        (void)file_id;
        (void)options;
        return "";
    }

    bool authenticate(const std::string& token) override {
        return !token.empty();
    }

    std::map<std::string, std::string> get_user_info() override {
        return {
            {"platform", "AliyunDrive"},
            {"status", "anonymous"}
        };
    }

    std::map<std::string, size_t> get_quota_info() override {
        return {
            {"used", 0},
            {"total", 0}
        };
    }
};

// 夸克网盘插件实现
class QuarkDrivePlugin : public ICloudStoragePlugin {
public:
    std::string platform_name() const override {
        return "QuarkDrive";
    }

    CloudPlatform platform_type() const override {
        return CloudPlatform::Quark;
    }

    bool can_handle(const std::string& url) const override {
        CloudPlatform platform = CloudLinkDetector::detect_platform(url);
        return platform == CloudPlatform::Quark;
    }

    CloudExtractionResult extract_share_link(const std::string& share_url,
                                            const std::string& password = "") override {
        (void)password;
        CloudExtractionResult result;
        result.platform_name = platform_name();
        result.platform_type = platform_type();

        std::string normalized_url = CloudLinkDetector::normalize_url(share_url);
        std::string file_id = CloudLinkDetector::extract_file_id(normalized_url, platform_type());

        if (file_id.empty()) {
            result.error_message = "无效的夸克网盘链接";
            return result;
        }

        CloudFileInfo file_info;
        file_info.id = file_id;
        file_info.share_url = normalized_url;

        // 尝试获取分享页面
        std::map<std::string, std::string> headers = {
            {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"}
        };

        std::string html = HttpClient::get(normalized_url, headers);
        if (!html.empty()) {
            std::regex title_regex("<title[^>]*>([^<]+)</title>");
            std::smatch match;
            if (std::regex_search(html, match, title_regex)) {
                std::string title = match[1].str();
                const size_t pos = title.find("夸克网盘");
                if (pos != std::string::npos) {
                    title = title.substr(0, pos);
                }
                while (!title.empty() && (title.back() == ' ' || title.back() == '-')) {
                    title.pop_back();
                }
                if (!title.empty()) {
                    file_info.name = title;
                }
            }
        }

        result.files.push_back(file_info);
        result.recognized = true;
        result.success = false;
        result.error_message = "需要使用夸克网盘客户端获取下载链接";

        return result;
    }

    std::string get_download_url(const std::string& file_id,
                                const CloudDownloadOptions& options = {}) override {
        (void)file_id;
        (void)options;
        return "";
    }

    bool authenticate(const std::string& token) override {
        return !token.empty();
    }

    std::map<std::string, std::string> get_user_info() override {
        return {
            {"platform", "QuarkDrive"},
            {"status", "anonymous"}
        };
    }

    std::map<std::string, size_t> get_quota_info() override {
        return {
            {"used", 0},
            {"total", 0}
        };
    }
};

// ============================================================================
// 轻量级网盘插件模板
// ----------------------------------------------------------------------------
// 处理分享链接识别、规范化、HTTP 页面标题解析等通用流程
// 具体平台只需提供：平台名称、平台枚举、提取密码前缀、无法直链的提示
// ============================================================================
class LightweightCloudPluginBase : public ICloudStoragePlugin {
public:
    CloudExtractionResult extract_share_link(const std::string& share_url,
                                            const std::string& password = "") override {
        CloudExtractionResult result;
        result.platform_name = platform_name();
        result.platform_type = platform_type();

        const std::string normalized_url = CloudLinkDetector::normalize_url(share_url);
        const std::string file_id = CloudLinkDetector::extract_file_id(normalized_url, platform_type());
        if (file_id.empty()) {
            result.error_message = "无效的" + platform_display_name() + "链接";
            return result;
        }

        CloudFileInfo file_info;
        file_info.id = file_id;
        file_info.share_url = normalized_url;
        file_info.password = password;

        const std::map<std::string, std::string> headers = {
            {"User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"}
        };
        const std::string html = HttpClient::get(normalized_url, headers);
        if (!html.empty()) {
            const std::string title = extract_html_title(html);
            if (!title.empty()) {
                file_info.name = cleanup_title(title);
            }
        }

        file_info.download_url = direct_download_url(normalized_url, file_id);

        result.files.push_back(file_info);
        result.recognized = true;
        result.success = !file_info.download_url.empty();
        if (!result.success) {
            result.error_message = resolve_hint();
        }
        return result;
    }

    std::string get_download_url(const std::string& file_id,
                                const CloudDownloadOptions& /*options*/ = {}) override {
        return direct_download_url({}, file_id);
    }

    bool authenticate(const std::string& token) override {
        return !token.empty();
    }

    std::map<std::string, std::string> get_user_info() override {
        return {
            {"platform", platform_name()},
            {"status", "anonymous"}
        };
    }

    std::map<std::string, size_t> get_quota_info() override {
        return {{"used", 0}, {"total", 0}};
    }

protected:
    virtual std::string direct_download_url(const std::string& share_url,
                                            const std::string& file_id) const {
        (void)share_url;
        (void)file_id;
        return {};
    }

    /// 平台中文展示名称，用于错误信息
    virtual std::string platform_display_name() const = 0;
    /// 返回需要进一步处理时的提示文本
    virtual std::string resolve_hint() const = 0;

private:
    static std::string extract_html_title(const std::string& html) {
        std::regex title_regex("<title[^>]*>([^<]+)</title>");
        std::smatch match;
        if (std::regex_search(html, match, title_regex)) {
            return match[1].str();
        }
        return {};
    }

    static std::string cleanup_title(std::string title) {
        const std::vector<std::string> suffixes = {
            "百度网盘", "阿里云盘", "夸克网盘", "腾讯微云", "115网盘",
            "PikPak", "MEGA", "Google Drive", "OneDrive", "Dropbox", "pCloud", "Nextcloud"
        };
        for (const auto& suffix : suffixes) {
            const size_t pos = title.find(suffix);
            if (pos != std::string::npos) {
                title.erase(pos);
                break;
            }
        }
        while (!title.empty() && (title.back() == ' ' || title.back() == '-' ||
                                  title.back() == '_' || title.back() == '|')) {
            title.pop_back();
        }
        return title;
    }
};

// 腾讯微云插件实现
class TencentWeiyunPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "TencentWeiyun"; }
    std::string platform_display_name() const override { return "腾讯微云"; }
    CloudPlatform platform_type() const override { return CloudPlatform::TencentWeiyun; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::TencentWeiyun;
    }
protected:
    std::string resolve_hint() const override {
        return "需要使用腾讯微云客户端或 QQ 账号登录获取下载链接";
    }
};

// 115 网盘插件实现
class Cloud115Plugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "Cloud115"; }
    std::string platform_display_name() const override { return "115网盘"; }
    CloudPlatform platform_type() const override { return CloudPlatform::Cloud115; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::Cloud115;
    }
protected:
    std::string resolve_hint() const override {
        return "需要使用 115 浏览器或 115 客户端登录获取下载链接";
    }
};

// PikPak 插件实现
class PikPakPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "PikPak"; }
    std::string platform_display_name() const override { return "PikPak"; }
    CloudPlatform platform_type() const override { return CloudPlatform::PikPak; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::PikPak;
    }
protected:
    std::string resolve_hint() const override {
        return "需要使用 PikPak 客户端登录获取下载链接";
    }
};

// MEGA 插件实现
class MegaPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "MEGA"; }
    std::string platform_display_name() const override { return "MEGA"; }
    CloudPlatform platform_type() const override { return CloudPlatform::Mega; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::Mega;
    }
protected:
    std::string resolve_hint() const override {
        return "需要 MEGA 账号或客户端解密后获取下载链接";
    }
};

// Google Drive 插件实现
class GoogleDrivePlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "GoogleDrive"; }
    std::string platform_display_name() const override { return "Google Drive"; }
    CloudPlatform platform_type() const override { return CloudPlatform::GoogleDrive; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::GoogleDrive;
    }

    bool authenticate(const std::string& token) override {
        if (token.empty()) return false;
        const auto response = HttpClient::get(
            "https://www.googleapis.com/drive/v3/about?fields=user(displayName,emailAddress),storageQuota(usage,limit)",
            {{"Authorization", "Bearer " + token}, {"Accept", "application/json"}});
        if (response.empty()) return false;
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto payload = json::parse(response);
            if (!payload.contains("user")) return false;
            auth_token_ = token;
            user_info_.clear();
            const auto& user = payload.at("user");
            if (user.contains("displayName")) user_info_["display_name"] = user.at("displayName").get<std::string>();
            if (user.contains("emailAddress")) user_info_["email"] = user.at("emailAddress").get<std::string>();
            quota_info_.clear();
            const auto& quota = payload.at("storageQuota");
            if (quota.contains("usage")) quota_info_["used"] = std::stoull(quota.at("usage").get<std::string>());
            if (quota.contains("limit")) quota_info_["total"] = std::stoull(quota.at("limit").get<std::string>());
            return true;
        } catch (...) {
            return false;
        }
#else
        return false;
#endif
    }

    std::map<std::string, std::string> get_user_info() override {
        if (user_info_.empty()) return {{"platform", platform_name()}, {"status", "anonymous"}};
        return user_info_;
    }

    std::map<std::string, size_t> get_quota_info() override {
        return quota_info_.empty() ? std::map<std::string, size_t>{{"used", 0}, {"total", 0}} : quota_info_;
    }

    std::string get_download_url(const std::string& file_id,
                                 const CloudDownloadOptions& options = {}) override {
        const std::string token = options.auth_token.empty() ? auth_token_ : options.auth_token;
        if (!token.empty() && !file_id.empty()) {
            return "https://www.googleapis.com/drive/v3/files/" + file_id + "?alt=media";
        }
        return direct_download_url({}, file_id);
    }
protected:
    std::string direct_download_url(const std::string&, const std::string& file_id) const override {
        if (file_id.empty()) return {};
        return "https://drive.usercontent.google.com/download?id=" + file_id +
               "&export=download&confirm=t";
    }

    std::string resolve_hint() const override {
        return "需要 Google 账号授权或 API Key 调用 Drive API 获取私有文件下载链接";
    }

private:
    std::string auth_token_;
    std::map<std::string, std::string> user_info_;
    std::map<std::string, size_t> quota_info_;
};

// OneDrive 插件实现
class OneDrivePlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "OneDrive"; }
    std::string platform_display_name() const override { return "OneDrive"; }
    CloudPlatform platform_type() const override { return CloudPlatform::OneDrive; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::OneDrive;
    }

    bool authenticate(const std::string& token) override {
        if (token.empty()) return false;
        const auto response = HttpClient::get(
            "https://graph.microsoft.com/v1.0/me?$select=id,displayName,mail,userPrincipalName,drive",
            {{"Authorization", "Bearer " + token}, {"Accept", "application/json"}});
        if (response.empty()) return false;
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto payload = json::parse(response);
            if (!payload.contains("id")) return false;
            auth_token_ = token;
            user_info_.clear();
            user_info_["id"] = payload.at("id").get<std::string>();
            if (payload.contains("displayName")) user_info_["display_name"] = payload.at("displayName").get<std::string>();
            if (payload.contains("mail")) user_info_["email"] = payload.at("mail").get<std::string>();
            if (payload.contains("userPrincipalName")) user_info_["user_principal_name"] = payload.at("userPrincipalName").get<std::string>();
            quota_info_.clear();
            if (payload.contains("drive") && payload.at("drive").contains("quota")) {
                const auto& quota = payload.at("drive").at("quota");
                if (quota.contains("used")) quota_info_["used"] = quota.at("used").get<size_t>();
                if (quota.contains("total")) quota_info_["total"] = quota.at("total").get<size_t>();
            }
            return true;
        } catch (...) {
            return false;
        }
#else
        return false;
#endif
    }

    std::map<std::string, std::string> get_user_info() override {
        if (user_info_.empty()) return {{"platform", platform_name()}, {"status", "anonymous"}};
        return user_info_;
    }

    std::map<std::string, size_t> get_quota_info() override {
        return quota_info_.empty() ? std::map<std::string, size_t>{{"used", 0}, {"total", 0}} : quota_info_;
    }

    std::string get_download_url(const std::string& file_id,
                                 const CloudDownloadOptions& options = {}) override {
        const std::string token = options.auth_token.empty() ? auth_token_ : options.auth_token;
        if (!token.empty() && !file_id.empty()) {
            return "https://graph.microsoft.com/v1.0/me/drive/items/" + file_id + "/content";
        }
        return direct_download_url({}, file_id);
    }
protected:
    std::string direct_download_url(const std::string& share_url, const std::string&) const override {
        if (share_url.empty()) return {};
        return "https://api.onedrive.com/v1.0/shares/u!" + base64url_encode(share_url) +
               "/root/content";
    }

    std::string resolve_hint() const override {
        return "需要 Microsoft 账号授权或 Graph API 获取下载链接";
    }

private:
    std::string auth_token_;
    std::map<std::string, std::string> user_info_;
    std::map<std::string, size_t> quota_info_;
};

// Dropbox 插件实现
class DropboxPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "Dropbox"; }
    std::string platform_display_name() const override { return "Dropbox"; }
    CloudPlatform platform_type() const override { return CloudPlatform::Dropbox; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::Dropbox;
    }

    bool authenticate(const std::string& token) override {
        if (token.empty()) return false;
        const std::map<std::string, std::string> headers = {
            {"Authorization", "Bearer " + token},
            {"Content-Type", "application/json"},
            {"Accept", "application/json"}
        };
        const auto account = HttpClient::post(
            "https://api.dropboxapi.com/2/users/get_current_account", "null", headers);
        if (account.empty()) return false;
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto account_payload = json::parse(account);
            if (!account_payload.contains("account_id")) return false;
            auth_token_ = token;
            user_info_.clear();
            user_info_["account_id"] = account_payload.at("account_id").get<std::string>();
            if (account_payload.contains("email")) user_info_["email"] = account_payload.at("email").get<std::string>();
            if (account_payload.contains("name") && account_payload.at("name").contains("display_name")) {
                user_info_["display_name"] = account_payload.at("name").at("display_name").get<std::string>();
            }

            const auto space = HttpClient::post(
                "https://api.dropboxapi.com/2/users/get_space_usage", "null", headers);
            quota_info_.clear();
            if (!space.empty()) {
                const auto space_payload = json::parse(space);
                if (space_payload.contains("used")) quota_info_["used"] = space_payload.at("used").get<size_t>();
                if (space_payload.contains("allocation") &&
                    space_payload.at("allocation").contains("allocated")) {
                    quota_info_["total"] = space_payload.at("allocation").at("allocated").get<size_t>();
                }
            }
            return true;
        } catch (...) {
            return false;
        }
#else
        return false;
#endif
    }

    std::map<std::string, std::string> get_user_info() override {
        if (user_info_.empty()) return {{"platform", platform_name()}, {"status", "anonymous"}};
        return user_info_;
    }

    std::map<std::string, size_t> get_quota_info() override {
        return quota_info_.empty() ? std::map<std::string, size_t>{{"used", 0}, {"total", 0}} : quota_info_;
    }
protected:
    std::string direct_download_url(const std::string& share_url, const std::string&) const override {
        if (share_url.empty()) return {};
        std::string url = share_url;
        const auto query = url.find('?');
        if (query == std::string::npos) {
            url += "?dl=1";
        } else {
            url += "&dl=1";
        }
        return url;
    }

    std::string resolve_hint() const override {
        return "需要 Dropbox OAuth 获取私有文件下载链接";
    }

private:
    std::string auth_token_;
    std::map<std::string, std::string> user_info_;
    std::map<std::string, size_t> quota_info_;
};

// Yandex Disk 插件实现
class YandexDiskPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "YandexDisk"; }
    std::string platform_display_name() const override { return "Yandex Disk"; }
    CloudPlatform platform_type() const override { return CloudPlatform::YandexDisk; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::YandexDisk;
    }

    bool authenticate(const std::string& token) override {
        if (token.empty()) return false;
        const auto response = HttpClient::get(
            "https://cloud-api.yandex.net/v1/disk",
            {{"Authorization", "OAuth " + token}, {"Accept", "application/json"}});
        if (response.empty()) return false;
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto payload = json::parse(response);
            if (!payload.contains("user")) return false;
            auth_token_ = token;
            user_info_.clear();
            const auto& user = payload.at("user");
            if (user.contains("login")) user_info_["login"] = user.at("login").get<std::string>();
            if (user.contains("display_name")) user_info_["display_name"] = user.at("display_name").get<std::string>();
            quota_info_.clear();
            if (payload.contains("used_space")) quota_info_["used"] = payload.at("used_space").get<size_t>();
            if (payload.contains("total_space")) quota_info_["total"] = payload.at("total_space").get<size_t>();
            return true;
        } catch (...) {
            return false;
        }
#else
        return false;
#endif
    }

    std::map<std::string, std::string> get_user_info() override {
        if (user_info_.empty()) return {{"platform", platform_name()}, {"status", "anonymous"}};
        return user_info_;
    }

    std::map<std::string, size_t> get_quota_info() override {
        return quota_info_.empty() ? std::map<std::string, size_t>{{"used", 0}, {"total", 0}} : quota_info_;
    }

    std::string get_download_url(const std::string& file_id,
                                 const CloudDownloadOptions& options = {}) override {
        const std::string token = options.auth_token.empty() ? auth_token_ : options.auth_token;
        if (token.empty() || file_id.empty()) return direct_download_url({}, file_id);
        const auto body = HttpClient::get(
            "https://cloud-api.yandex.net/v1/disk/resources/download?path=" + url_encode(file_id),
            {{"Authorization", "OAuth " + token}, {"Accept", "application/json"}});
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto payload = json::parse(body);
            if (payload.contains("href")) return payload.at("href").get<std::string>();
        } catch (...) {
            return {};
        }
#else
        (void)body;
#endif
        return {};
    }
protected:
    std::string direct_download_url(const std::string& share_url, const std::string&) const override {
        if (share_url.empty()) return {};
        const std::string endpoint =
            "https://cloud-api.yandex.net/v1/disk/public/resources/download?public_key=" +
            url_encode(share_url);
        const std::string body = HttpClient::get(endpoint, {
            {"Accept", "application/json"},
            {"User-Agent", "Falcon/1.0"}
        });
        if (body.empty()) return {};
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto response = json::parse(body);
            if (response.contains("href")) return response.at("href").get<std::string>();
        } catch (...) {
            return {};
        }
#else
        (void)body;
#endif
        return {};
    }

    std::string resolve_hint() const override {
        return "需要 Yandex Disk API 返回公开资源下载地址，或使用账号授权访问私有文件";
    }

private:
    std::string auth_token_;
    std::map<std::string, std::string> user_info_;
    std::map<std::string, size_t> quota_info_;
};

// pCloud plugin: HTTP/JSON REST, authenticated with an OAuth token
class PcloudPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "Pcloud"; }
    std::string platform_display_name() const override { return "pCloud"; }
    CloudPlatform platform_type() const override { return CloudPlatform::Pcloud; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::Pcloud;
    }

    bool authenticate(const std::string& token) override {
        if (token.empty()) return false;
        const auto body = HttpClient::get(
            "https://api.pcloud.com/userinfo",
            {{"Authorization", "Bearer " + token}, {"Accept", "application/json"}});
        if (body.empty()) return false;
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto payload = json::parse(body);
            if (!payload.contains("result") || payload.at("result").get<int>() != 0) return false;
            if (!payload.contains("email")) return false;
            auth_token_ = token;
            user_info_.clear();
            user_info_["email"] = payload.at("email").get<std::string>();
            if (payload.contains("userid")) user_info_["user_id"] =
                std::to_string(payload.at("userid").get<long long>());
            quota_info_.clear();
            if (payload.contains("usedquota")) quota_info_["used"] = payload.at("usedquota").get<size_t>();
            if (payload.contains("quota")) quota_info_["total"] = payload.at("quota").get<size_t>();
            return true;
        } catch (...) {
            return false;
        }
#else
        return false;
#endif
    }

    std::map<std::string, std::string> get_user_info() override {
        if (user_info_.empty()) return {{"platform", platform_name()}, {"status", "anonymous"}};
        return user_info_;
    }

    std::map<std::string, size_t> get_quota_info() override {
        return quota_info_.empty() ? std::map<std::string, size_t>{{"used", 0}, {"total", 0}} : quota_info_;
    }

    std::string get_download_url(const std::string& file_id,
                                 const CloudDownloadOptions& options = {}) override {
        const std::string token = options.auth_token.empty() ? auth_token_ : options.auth_token;
        if (token.empty() || file_id.empty()) return direct_download_url({}, file_id);
        const auto body = HttpClient::get(
            "https://api.pcloud.com/getfilelink?fileid=" + url_encode(file_id),
            {{"Authorization", "Bearer " + token}, {"Accept", "application/json"}});
#ifdef HAVE_NLOHMANN_JSON
        try {
            const auto payload = json::parse(body);
            if (payload.contains("result") && payload.at("result").get<int>() == 0 &&
                payload.contains("hosts") && payload.at("hosts").is_array() &&
                payload.at("hosts").size() > 0 && payload.contains("path")) {
                return "https://" + payload.at("hosts")[0].get<std::string>() + payload.at("path").get<std::string>();
            }
        } catch (...) {
            return {};
        }
#else
        (void)body;
#endif
        return {};
    }
protected:
    std::string direct_download_url(const std::string&, const std::string&) const override {
        // pCloud share pages (u.pc.cd short links / publink show) return an
        // HTML page, not the file body: the direct link requires
        // /getpublinkdownload or an authenticated API call, so none is
        // produced here.
        return {};
    }

    std::string resolve_hint() const override {
        return "pCloud 分享页不是文件实体，需登录态调用 /getpublinkdownload 获取直链";
    }

private:
    std::string auth_token_;
    std::map<std::string, std::string> user_info_;
    std::map<std::string, size_t> quota_info_;
};

} // namespace falcon

// ============================================================================
// SPI 工厂：由 spi_entry.cpp 调用，创建默认插件集合
// ============================================================================
namespace falcon {

// Nextcloud plugin: public share links download directly (the /download
// suffix); private files would go through WebDAV (account plus app password
// over the host HTTP surface), which this version leaves out.
class NextcloudPlugin : public LightweightCloudPluginBase {
public:
    std::string platform_name() const override { return "Nextcloud"; }
    std::string platform_display_name() const override { return "Nextcloud"; }
    CloudPlatform platform_type() const override { return CloudPlatform::Nextcloud; }
    bool can_handle(const std::string& url) const override {
        return CloudLinkDetector::detect_platform(url) == CloudPlatform::Nextcloud;
    }
protected:
    std::string direct_download_url(const std::string& share_url,
                                    const std::string& file_id) const override {
        if (share_url.empty() || file_id.empty()) return {};
        // Nextcloud public share: appending /download yields the file body directly.
        std::string base = share_url;
        const size_t query_pos = base.find('?');
        if (query_pos != std::string::npos) base.erase(query_pos);
        while (!base.empty() && base.back() == '/') base.pop_back();
        if (base.size() >= 9 && base.compare(base.size() - 9, 9, "/download") == 0) return base;
        return base + "/download";
    }

    std::string resolve_hint() const override {
        return "Nextcloud 公共分享链接可直接下载；私有文件需 WebDAV 凭据";
    }
};

std::vector<std::unique_ptr<ICloudStoragePlugin>> create_default_cloud_plugins() {
    std::vector<std::unique_ptr<ICloudStoragePlugin>> plugins;
    plugins.push_back(std::make_unique<LanzouCloudPlugin>());
    plugins.push_back(std::make_unique<BaiduNetdiskPlugin>());
    plugins.push_back(std::make_unique<AliyunDrivePlugin>());
    plugins.push_back(std::make_unique<QuarkDrivePlugin>());
    plugins.push_back(std::make_unique<TencentWeiyunPlugin>());
    plugins.push_back(std::make_unique<Cloud115Plugin>());
    plugins.push_back(std::make_unique<PikPakPlugin>());
    plugins.push_back(std::make_unique<MegaPlugin>());
    plugins.push_back(std::make_unique<GoogleDrivePlugin>());
    plugins.push_back(std::make_unique<OneDrivePlugin>());
    plugins.push_back(std::make_unique<DropboxPlugin>());
    plugins.push_back(std::make_unique<YandexDiskPlugin>());
    plugins.push_back(std::make_unique<PcloudPlugin>());
    plugins.push_back(std::make_unique<NextcloudPlugin>());
    return plugins;
}

} // namespace falcon

namespace falcon {

std::string cloud_http_get(const std::string& url,
                           const std::map<std::string, std::string>& headers,
                           int timeout) {
    return HttpClient::get(url, headers, timeout);
}

} // namespace falcon
