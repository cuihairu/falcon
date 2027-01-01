/**
 * @file s3_browser.cpp
 * @brief S3资源浏览器实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "../cloud_delete_scope.hpp"
#include <falcon/storage/s3_browser.hpp>
#include <falcon/detail/injection.hpp>
#include <falcon/storage/cloud_url_protocols.hpp>
#include <falcon/logger.hpp>

#include "s3_list_xml.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <system_error>
#include <algorithm>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <utility>
#include <vector>

#ifdef FALCON_ENABLE_CRYPTO_STORAGE_BROWSERS
#include <falcon/storage/s3_authenticator.hpp>
#endif

#ifdef FALCON_BROWSER_NO_JSON
#pragma message "Warning: Compiling S3 browser without JSON support. Some features may not work."
#endif

using json = nlohmann::json;

namespace falcon {

// S3UrlParser 实现
S3Url S3UrlParser::parse(const std::string& url) {
    using namespace cloud;

    S3Url s3_url;

    if (starts_with_protocol(url, PROTOCOL_S3)) {
        // 使用协议常量自动计算偏移量，无需魔法数字！
        size_t bucket_start = PROTOCOL_S3.size();  // 自动 = 5
        size_t bucket_end = url.find('/', bucket_start);

        if (bucket_end == std::string::npos) {
            s3_url.bucket = url.substr(bucket_start);
        } else {
            s3_url.bucket = url.substr(bucket_start, bucket_end - bucket_start);
            s3_url.key = url.substr(bucket_end + 1);
        }
    }

    return s3_url;
}

// ---- SigV4 签名辅助（仅凭证路径使用；匿名路径保持既有 Date/Host） ----

/// ASCII 小写化（SigV4 规范形态要求签名头名一律小写）
static std::string to_lower_ascii(const std::string& s) {
    std::string out = s;
    for (auto& c : out) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }
    return out;
}

/// x-amz-date 取值（ISO 8601 基本格式，UTC）
static std::string amz_date_of(const std::chrono::system_clock::time_point& tp) {
    auto time_t = std::chrono::system_clock::to_time_t(tp);
    struct tm timeinfo{};
#ifdef _WIN32
    gmtime_s(&timeinfo, &time_t);
#else
    gmtime_r(&time_t, &timeinfo);
#endif
    char buffer[32];
    strftime(buffer, sizeof(buffer), "%Y%m%dT%H%M%SZ", &timeinfo);
    return std::string(buffer);
}

/// 查询串拆键值对（按 '&' 分段、首个 '=' 分键值；解码由调用方完成）
static std::vector<std::pair<std::string, std::string>> split_query(
    const std::string& query) {
    std::vector<std::pair<std::string, std::string>> pairs;
    size_t start = 0;
    while (start <= query.size()) {
        size_t amp = query.find('&', start);
        if (amp == std::string::npos) {
            amp = query.size();
        }
        const std::string piece = query.substr(start, amp - start);
        if (!piece.empty()) {
            const size_t eq = piece.find('=');
            if (eq == std::string::npos) {
                pairs.emplace_back(piece, "");
            } else {
                pairs.emplace_back(piece.substr(0, eq), piece.substr(eq + 1));
            }
        }
        if (amp == query.size()) {
            break;
        }
        start = amp + 1;
    }
    return pairs;
}

/// %XX 十六进制解码（查询值还原为原始字节；不做 '+' 转空格——
/// S3 规范编码只用 %XX 形态）
static std::string url_decode(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && std::isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            const std::string hex = s.substr(i + 1, 2);
            out += static_cast<char>(std::strtol(hex.c_str(), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

/**
 * @brief S3浏览器实现细节
 */
class S3Browser::Impl {
public:
    Impl() {
        // 注入命中时短路真实调用，避免已创建句柄在 throw 路径泄漏
        curl_ = detail::inject_failure(detail::InjectPoint::CurlEasyInit)
                    ? nullptr
                    : curl_easy_init();
        if (!curl_) {
            throw std::runtime_error("Failed to initialize CURL");
        }
    }

    ~Impl() {
        if (curl_) {
            curl_easy_cleanup(curl_);
        }
    }

    // 连接测试细分结果（NAS 节点页连接测试按此分类展示，NAS-004/005）
    ConnectionStatus probe_status_ = ConnectionStatus::NotConnected;
    CURLcode last_curl_code_ = CURLE_OK;
    long last_http_status_ = 0;

    /// 由最近一次请求的传输结果/HTTP 状态归类连接测试结论
    ConnectionStatus classify_probe(bool request_ok) const {
        if (request_ok) {
            return ConnectionStatus::Connected;
        }
        if (last_curl_code_ != CURLE_OK) {
            switch (last_curl_code_) {
            case CURLE_OPERATION_TIMEDOUT:
            case CURLE_COULDNT_RESOLVE_HOST:
            case CURLE_COULDNT_RESOLVE_PROXY:
            case CURLE_COULDNT_CONNECT:
            case CURLE_SSL_CONNECT_ERROR:
            case CURLE_SSL_CIPHER:
            case CURLE_PEER_FAILED_VERIFICATION:  // 含旧名 CURLE_SSL_CACERT（同值）
                return ConnectionStatus::Unreachable;
            default:
                return ConnectionStatus::Failed;
            }
        }
        if (last_http_status_ == 401 || last_http_status_ == 403) {
            return ConnectionStatus::AuthRejected;
        }
        return ConnectionStatus::Failed;
    }

    std::string build_s3_url(const std::string& bucket, const std::string& key = "") {
        // 自定义 endpoint（S3 兼容服务，如 MinIO）走 path-style：endpoint/bucket/key；
        // 否则用 AWS 官方 virtual-host 风格域名
        if (!s3_url_.endpoint.empty()) {
            std::string url = s3_url_.endpoint;
            if (url.back() == '/') {
                url.pop_back();
            }
            url += "/" + bucket;
            if (!key.empty()) {
                url += "/" + encode_key(key);
            }
            return url;
        }
        std::string url = "https://" + bucket + ".s3." + s3_url_.region + ".amazonaws.com";
        if (!key.empty()) {
            url += "/" + encode_key(key);
        }
        return url;
    }

    /// S3 对象 key 编码：逐段编码、保留 '/'（url_encode 会把 '/' 编成 %2F，
    /// 导致子目录 key 的对象在真实服务上必然 404）
    std::string encode_key(const std::string& key) {
        std::string out;
        size_t start = 0;
        while (true) {
            size_t slash = key.find('/', start);
            out += url_encode(key.substr(start, slash == std::string::npos
                                                   ? std::string::npos
                                                   : slash - start));
            if (slash == std::string::npos) {
                break;
            }
            out += '/';
            start = slash + 1;
        }
        return out;
    }

    std::string perform_s3_request(
        const std::string& method,
        const std::string& url,
        const std::map<std::string, std::string>& headers,
        const std::string& body = "",
        std::map<std::string, std::string>* response_headers = nullptr,
        bool* ok = nullptr) {

        curl_easy_setopt(curl_, CURLOPT_URL, url.c_str());
        if (method == "HEAD") {
            // CURLOPT_NOBODY 才是真正的 HEAD：curl 不再期待响应体
            //（CURLOPT_CUSTOMREQUEST 只改方法字符串，响应仍按 GET 处理，
            //  且其残留会覆盖 NOBODY 的方法切换——handle 复用必须互斥清设）
            curl_easy_setopt(curl_, CURLOPT_NOBODY, 1L);
            curl_easy_setopt(curl_, CURLOPT_CUSTOMREQUEST, nullptr);
        } else {
            curl_easy_setopt(curl_, CURLOPT_NOBODY, 0L);
            curl_easy_setopt(curl_, CURLOPT_CUSTOMREQUEST, method.c_str());
        }

        // 请求头：有凭据时 SigV4 头签名（MinIO/RustFS/AWS 等强制鉴权
        // 服务必需——此前只发 Date/Host 的匿名请求对这类服务必然 403
        // AccessDenied）；无凭据保持匿名请求（公共桶可读），与旧行为
        // 一致。OpenSSL 不可用的构建同样回落匿名模式
        std::map<std::string, std::string> signed_headers;
#ifdef FALCON_ENABLE_CRYPTO_STORAGE_BROWSERS
        if (!config_.access_key_id.empty() && !config_.secret_access_key.empty()) {
            // URL 拆规范 URI（path 部分）与查询参数（原始值——规范编
            // 码与排序由签名器完成；线上查询值先解码还原，避免二次编码）
            std::string canonical_uri = "/";
            std::map<std::string, std::string> query_params;
            const size_t scheme_end = url.find("://");
            const size_t authority_start =
                (scheme_end == std::string::npos) ? 0 : scheme_end + 3;
            const size_t query_begin = url.find('?', authority_start);
            const size_t path_begin = url.find('/', authority_start);
            if (path_begin != std::string::npos) {
                canonical_uri = url.substr(
                    path_begin,
                    (query_begin == std::string::npos ? url.size() : query_begin) -
                        path_begin);
            }
            if (query_begin != std::string::npos) {
                for (const auto& pair : split_query(url.substr(query_begin + 1))) {
                    query_params[url_decode(pair.first)] = url_decode(pair.second);
                }
            }

            // SigV4 规范形态：签名头名一律小写；签名集合 = 调用方头 +
            // host + x-amz-date + x-amz-content-sha256，线上发出的头与
            // 参与签名的头保持一一对应
            for (const auto& [key, value] : headers) {
                signed_headers[to_lower_ascii(key)] = value;
            }
            signed_headers["host"] = get_host_from_url(url);
            const auto now = std::chrono::system_clock::now();
            signed_headers["x-amz-date"] = amz_date_of(now);
            signed_headers["x-amz-content-sha256"] =
                S3Authenticator::sha256(body);
            signed_headers["Authorization"] = S3Authenticator::sign_request(
                method, canonical_uri, signed_headers, body,
                config_.access_key_id, config_.secret_access_key,
                config_.region, "s3", now, query_params);
        } else {
            FALCON_LOG_WARN("No AWS credentials provided, sending anonymous request");
        }
#else
        FALCON_LOG_WARN("No AWS credentials provided");
#endif

        if (signed_headers.empty()) {
            // 匿名路径保持既有形态（Date/Host）
            signed_headers["Date"] = get_current_time();
            signed_headers["Host"] = get_host_from_url(url);
        }

        curl_slist* header_list = nullptr;
        for (const auto& [key, value] : signed_headers) {
            std::string header = key + ": " + value;
            header_list = curl_slist_append(header_list, header.c_str());
        }

        if (header_list) {
            curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, header_list);
        }

        // 设置请求体（handle 复用：空 body 请求传合法空串指针——置
        // nullptr 会让 curl 退回 read-callback 传输，GET 请求也被套上
        // Transfer-Encoding: chunked + Expect: 100-continue（线上抓包
        // 实证），签名校验型服务端（RustFS/MinIO）直接 403 拒收）。
        // 显式 POSTFIELDSIZE：无长度时 curl 按 strlen 取体长，含 NUL
        // 的二进制上传会被截断（UI-CLOUD-002 对象上传）
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDS,
                         body.empty() ? "" : body.c_str());
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDSIZE,
                         static_cast<long>(body.size()));

        std::string response;
        curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response);

        // 响应头回传（HEAD 的元数据只在头部）
        std::map<std::string, std::string> header_map;
        curl_easy_setopt(curl_, CURLOPT_HEADERFUNCTION, HeaderCallback);
        curl_easy_setopt(curl_, CURLOPT_HEADERDATA, &header_map);

        CURLcode res = curl_easy_perform(curl_);

        if (header_list) {
            curl_slist_free_all(header_list);
        }

        if (response_headers) {
            *response_headers = std::move(header_map);
        }

        // HTTP 层失败（4xx/5xx）同样视为请求失败：成功与否不能只看
        // 传输结果，S3 用状态码表达对象不存在/权限不足等业务错误
        long status = 0;
        curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &status);
        last_curl_code_ = res;
        last_http_status_ = status;
        const bool request_ok = (res == CURLE_OK) && status >= 200 && status < 400;
        if (ok) {
            *ok = request_ok;
        }

        if (!request_ok) {
            if (res != CURLE_OK) {
                FALCON_LOG_ERROR("S3 request failed: {}", curl_easy_strerror(res));
            } else {
                FALCON_LOG_ERROR("S3 request failed with HTTP status {}", status);
            }
            return "";
        }

        return response;
    }

    RemoteResource parse_s3_object(const json& obj, [[maybe_unused]] const ListOptions& options) {
        RemoteResource res;

        if (obj.contains("Key")) {
            std::string key = obj["Key"];
            res.name = key.substr(key.find_last_of('/') + 1);
            res.path = key;
        }

        if (obj.contains("Size")) {
            res.size = obj["Size"];
        }

        if (obj.contains("LastModified")) {
            res.modified_time = obj["LastModified"];
        }

        if (obj.contains("ETag")) {
            res.etag = obj["ETag"];
        }

        if (obj.contains("StorageClass")) {
            res.metadata["storage_class"] = obj["StorageClass"];
        }

        res.type = ResourceType::File;

        return res;
    }

    bool apply_filter(const RemoteResource& res, const ListOptions& options) {
        // 隐藏文件过滤
        if (!options.show_hidden && res.name[0] == '.') {
            return false;
        }

        // 通配符过滤
        if (!options.filter.empty() && !match_wildcard(res.name, options.filter)) {
            return false;
        }

        return true;
    }

    void sort_resources(std::vector<RemoteResource>& resources, const ListOptions& options) {
        if (options.sort_by == "name") {
            std::sort(resources.begin(), resources.end(),
                [&](const RemoteResource& a, const RemoteResource& b) {
                    if (options.sort_desc) {
                        return a.name > b.name;
                    }
                    return a.name < b.name;
                });
        } else if (options.sort_by == "size") {
            std::sort(resources.begin(), resources.end(),
                [&](const RemoteResource& a, const RemoteResource& b) {
                    if (options.sort_desc) {
                        return a.size > b.size;
                    }
                    return a.size < b.size;
                });
        } else if (options.sort_by == "modified_time") {
            std::sort(resources.begin(), resources.end(),
                [&](const RemoteResource& a, const RemoteResource& b) {
                    if (options.sort_desc) {
                        return a.modified_time > b.modified_time;
                    }
                    return a.modified_time < b.modified_time;
                });
        }
    }

    std::string normalize_path(const std::string& path) {
        if (path.empty() || path == "/") return "/";

        std::string result = path;
        if (result.back() != '/') {
            result += "/";
        }

        return result;
    }

    bool test_connection() {
        std::string url = build_s3_url(s3_url_.bucket);
        std::string response = perform_s3_request("GET", url + "?max-keys=1", {});
        probe_status_ = classify_probe(!response.empty());

        return !response.empty();
    }

    std::string get_current_time() {
        time_t now = time(nullptr);
        struct tm timeinfo{};
#ifdef _WIN32
        gmtime_s(&timeinfo, &now);
#else
        gmtime_r(&now, &timeinfo);
#endif
        char buffer[80];
        strftime(buffer, sizeof(buffer), "%a, %d %b %Y %H:%M:%S GMT", &timeinfo);
        return std::string(buffer);
    }

    std::string get_host_from_url(const std::string& url) {
        size_t host_start = url.find("://") + 3;
        size_t host_end = url.find('/', host_start);
        if (host_end == std::string::npos) {
            host_end = url.length();
        }
        return url.substr(host_start, host_end - host_start);
    }

    bool match_wildcard(const std::string& str, const std::string& pattern) {
        if (pattern == "*") return true;

        size_t pos = pattern.find('*');
        if (pos == std::string::npos) {
            return str == pattern;
        }

        std::string prefix = pattern.substr(0, pos);
        std::string suffix = pattern.substr(pos + 1);

        return str.length() >= prefix.length() + suffix.length() &&
               str.substr(0, prefix.length()) == prefix &&
               str.substr(str.length() - suffix.length()) == suffix;
    }

    std::string url_encode(const std::string& str) {
        std::ostringstream encoded;
        encoded.fill('0');
        encoded << std::hex;

        for (char c : str) {
            if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
                encoded << c;
            } else {
                encoded << '%' << std::uppercase << std::setw(2)
                        << static_cast<int>(static_cast<unsigned char>(c));
            }
        }

        return encoded.str();
    }

    static size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* userp) {
        userp->append((char*)contents, size * nmemb);
        return size * nmemb;
    }

    static size_t HeaderCallback(void* contents, size_t size, size_t nmemb, void* userp) {
        auto* headers = static_cast<std::map<std::string, std::string>*>(userp);
        std::string line(static_cast<char*>(contents), size * nmemb);
        // 去掉行终止符
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        const auto colon = line.find(':');
        if (colon != std::string::npos && colon > 0) {
            std::string key = line.substr(0, colon);
            std::string value = line.substr(colon + 1);
            // 值前导空白剔除（HTTP 允许 ": value"）
            size_t begin = value.find_first_not_of(" \t");
            value = (begin == std::string::npos) ? "" : value.substr(begin);
            (*headers)[key] = value;
        }
        return size * nmemb;
    }

    CURL* curl_;
    S3Config config_;
    S3Url s3_url_;
    std::string current_path_;
};

// S3Browser 公共接口实现
ConnectionStatus S3Browser::last_connection_status() const {
    return p_impl_->probe_status_;
}

S3Browser::S3Browser() : p_impl_(std::make_unique<Impl>()) {}

S3Browser::~S3Browser() = default;

std::string S3Browser::get_name() const {
    return "S3";
}

std::vector<std::string> S3Browser::get_supported_protocols() const {
    return {"s3", "s3n", "aws"};
}

bool S3Browser::can_handle(const std::string& url) const {
    return url.find("s3://") == 0 ||
           url.find(".s3.") != std::string::npos ||
           url.find("s3.amazonaws.com") != std::string::npos;
}

bool S3Browser::connect(const std::string& url,
                         const std::map<std::string, std::string>& options) {
    // 解析S3 URL
    p_impl_->s3_url_ = S3UrlParser::parse(url);

    // 设置认证信息
    auto it = options.find("access_key_id");
    if (it != options.end()) {
        p_impl_->config_.access_key_id = it->second;
    }

    it = options.find("secret_access_key");
    if (it != options.end()) {
        p_impl_->config_.secret_access_key = it->second;
    }

    it = options.find("region");
    if (it != options.end()) {
        p_impl_->config_.region = it->second;
        p_impl_->s3_url_.region = it->second;
    }

    it = options.find("endpoint");
    if (it != options.end()) {
        p_impl_->s3_url_.endpoint = it->second;
    }

    // 可选超时（秒）：连接测试传入防探活吊死；常规连接不传行为不变
    it = options.find("timeout_seconds");
    if (it != options.end()) {
        const long seconds = std::atol(it->second.c_str());
        if (seconds > 0) {
            curl_easy_setopt(p_impl_->curl_, CURLOPT_TIMEOUT_MS, seconds * 1000L);
            curl_easy_setopt(p_impl_->curl_, CURLOPT_CONNECTTIMEOUT_MS, seconds * 1000L);
        }
    }

    // 测试连接
    return p_impl_->test_connection();
}

void S3Browser::disconnect() {
    // S3是无状态协议
}

std::vector<RemoteResource> S3Browser::list_directory(
    const std::string& path,
    const ListOptions& options) {

    std::vector<RemoteResource> resources;

    // 构建List Objects请求
    std::string list_url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket) + "?list-type=2";

    if (!path.empty() && path != "/") {
        list_url += "&prefix=" + p_impl_->url_encode(path);
        if (path.back() != '/') {
            list_url += "/";
        }
    }

    // 非递归带 delimiter：只回本层 Contents + CommonPrefixes（目录条目）。
    // 不带 delimiter 时真 S3/MinIO/RustFS 会平铺返回全部嵌套对象——
    // RustFS 实测根列表把 docs/hello.txt 当根级文件吐出（目录不可见）。
    // 递归不带 delimiter：服务端一次返回全部层级的对象，无需逐前缀下钻。
    if (!options.recursive) {
        list_url += "&delimiter=/";
    }

    list_url += "&max-keys=" + std::to_string(options.include_metadata ? 1000 : 100);

    // 发送请求
    std::string response = p_impl_->perform_s3_request("GET", list_url, {});

    if (response.empty()) {
        FALCON_LOG_ERROR("Failed to list S3 directory");
        return resources;
    }

    // 解析响应：ListObjectsV2 真 S3/MinIO/R2/B2/Wasabi/GCS 一律应答 XML
    // ——此前仅有的 JSON 解析只对早期测试 mock 的 {"Contents":[...]} 通，
    // 与真实协议面不符（MinIO 实测 list_directory 恒空）。XML 优先；JSON
    // 形态保留为兼容路径（早期 mock/自定义网关）。
    std::vector<detail::S3ListEntry> entries;
    if (detail::parse_s3_list_bucket_result(response, &entries)) {
        for (auto& entry : entries) {
            if (entry.is_prefix && options.recursive) {
                continue;  // 递归模式下前缀只用于下钻，不再重复入列
            }
            RemoteResource res;
            res.name = entry.key.substr(entry.key.find_last_of('/') + 1);
            res.path = entry.key;
            if (entry.is_prefix) {
                res.type = ResourceType::Directory;
            } else {
                res.type = ResourceType::File;
                res.size = entry.size;
                res.modified_time = std::move(entry.last_modified);
                res.etag = std::move(entry.etag);
                if (!entry.storage_class.empty()) {
                    res.metadata["storage_class"] = std::move(entry.storage_class);
                }
            }
            if (p_impl_->apply_filter(res, options)) {
                resources.push_back(std::move(res));
            }
        }

        // 处理CommonPrefixes（子目录）：递归模式只用于下钻（与前缀本身
        // 不重复出现在结果里，保持既有递归语义）；非递归模式前缀作为
        // 目录条目返回（此前目录条目在任何模式下都不可见）
        if (options.recursive) {
            for (const auto& entry : entries) {
                if (!entry.is_prefix) {
                    continue;
                }
                std::vector<RemoteResource> sub_resources =
                    list_directory(entry.key, options);
                resources.insert(resources.end(),
                                 std::make_move_iterator(sub_resources.begin()),
                                 std::make_move_iterator(sub_resources.end()));
            }
        }
        p_impl_->sort_resources(resources, options);
        return resources;
    }

#ifndef FALCON_BROWSER_NO_JSON
    try {
        json json_response = json::parse(response);

        if (json_response.contains("Contents")) {
            for (const auto& obj : json_response["Contents"]) {
                RemoteResource res = p_impl_->parse_s3_object(obj, options);
                if (p_impl_->apply_filter(res, options)) {
                    resources.push_back(res);
                }
            }
        }

        // 处理CommonPrefixes（子目录）
        if (options.recursive) {
            if (json_response.contains("CommonPrefixes")) {
                for (const auto& prefix : json_response["CommonPrefixes"]) {
                    std::string prefix_name = prefix["Prefix"];
                    if (prefix_name.back() == '/') {
                        prefix_name = prefix_name.substr(0, prefix_name.length() - 1);
                    }

                    // 递归列出子目录
                    std::string sub_dir = prefix_name;
                    if (!sub_dir.empty()) {
                        std::vector<RemoteResource> sub_resources =
                            list_directory(sub_dir, options);
                        resources.insert(resources.end(),
                                   std::make_move_iterator(sub_resources.begin()),
                                   std::make_move_iterator(sub_resources.end()));
                    }
                }
            }
        }

    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to parse S3 response: {}", e.what());
    }
#endif

    // 排序
    p_impl_->sort_resources(resources, options);

    return resources;
}

RemoteResource S3Browser::get_resource_info(const std::string& path) {
    RemoteResource info;

    // 使用HEAD请求获取对象信息
    std::string url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket, path);

    // HEAD 无响应体，成功与否看请求结果；元数据在响应头里回传
    std::map<std::string, std::string> response_headers;
    bool ok = false;
    p_impl_->perform_s3_request("HEAD", url, {}, "", &response_headers, &ok);

    if (ok) {
        // 解析响应头获取信息
        info.path = path;
        info.name = path.substr(path.find_last_of('/') + 1);
        info.type = ResourceType::File;

        // 从响应头提取信息
        auto content_length = response_headers.find("Content-Length");
        if (content_length != response_headers.end()) {
            info.size = std::stoull(content_length->second);
        }

        auto last_modified = response_headers.find("Last-Modified");
        if (last_modified != response_headers.end()) {
            info.modified_time = last_modified->second;
        }

        auto etag = response_headers.find("ETag");
        if (etag != response_headers.end()) {
            info.etag = etag->second;
        }

        auto content_type = response_headers.find("Content-Type");
        if (content_type != response_headers.end()) {
            info.mime_type = content_type->second;
        }
    }

    return info;
}

bool S3Browser::create_directory(const std::string& path, [[maybe_unused]] bool recursive) {
    // S3使用PUT操作创建目录对象
    std::string dir_path = path;
    if (dir_path.back() != '/') {
        dir_path += "/";
    }

    std::string url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket, dir_path);

    std::map<std::string, std::string> headers;
    headers["Content-Type"] = "application/x-directory";
    headers["x-amz-meta-type"] = "directory";

    // S3 的写操作成功响应通常无响应体（204 No Content），按请求结果判定
    bool ok = false;
    p_impl_->perform_s3_request("PUT", url, headers, "", nullptr, &ok);

    return ok;
}

bool S3Browser::remove(const std::string& path, bool recursive) {
    if (recursive && !falcon::storage::detail::safe_delete_key(path)) return false;
    std::string url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket, path);

    if (recursive) {
        // 递归删除需要先列出所有对象并删除
        ListOptions options;
        options.recursive = true;
        auto resources = list_directory(path, options);

        // 从最深的对象开始删除
        std::sort(resources.begin(), resources.end(),
            [](const RemoteResource& a, const RemoteResource& b) {
                return a.path > b.path;
            });

        for (const auto& res : resources) {
            if (!falcon::storage::detail::delete_child(path, res.path)) continue;
            std::string obj_url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket, res.path);
            p_impl_->perform_s3_request("DELETE", obj_url, {});
        }
    }

    // 删除指定路径。目录标记对象是尾斜杠 key：无斜杠 DELETE 命不中
    // 标记（S3 对不存在 key 也回 2xx，静默漏删），两种形态一并清理
    bool ok = false;
    p_impl_->perform_s3_request("DELETE", url, {}, "", nullptr, &ok);
    bool marker_ok = true;
    if (!path.empty() && path.back() != '/') {
        marker_ok = false;
        p_impl_->perform_s3_request("DELETE", url + "/", {}, "", nullptr,
                                    &marker_ok);
    }

    return ok && marker_ok;
}

bool S3Browser::rename(const std::string& old_path, const std::string& new_path) {
    // S3不支持直接重命名，需要复制然后删除
    if (copy(old_path, new_path)) {
        return remove(old_path);
    }
    return false;
}

bool S3Browser::copy(const std::string& source_path, const std::string& dest_path) {
    // 使用S3复制API。目录在 S3 中是尾斜杠的 0 字节标记对象：源按原样
    // 复制 404（NoSuchKey）时回退尝试尾斜杠形态（RustFS 实测），
    // 目标同步补斜杠保持目录语义
    std::string dest_url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket, dest_path);

    for (const bool with_slash : {false, true}) {
        const std::string source = with_slash
                                       ? std::string(source_path).append("/")
                                       : source_path;
        const std::string dest = with_slash
                                     ? std::string(dest_path).append("/")
                                     : dest_path;
        std::string dest_url_slashed = dest_url;
        if (with_slash) {
            dest_url_slashed = p_impl_->build_s3_url(p_impl_->s3_url_.bucket, dest);
        }

        std::map<std::string, std::string> headers;
        headers["x-amz-copy-source"] =
            "/" + p_impl_->s3_url_.bucket + "/" + source;

        bool ok = false;
        p_impl_->perform_s3_request("PUT", dest_url_slashed, headers, "",
                                    nullptr, &ok);
        if (ok) {
            return true;
        }
    }
    return false;
}

bool S3Browser::exists(const std::string& path) {
    RemoteResource info = get_resource_info(path);
    return !info.name.empty();
}

bool S3Browser::supports_upload() const {
    return true;
}

bool S3Browser::upload_file(const std::string& local_path,
                            const std::string& remote_path) {
    // 对象上传（todo UI-CLOUD-002）：PUT 整个本地文件到 bucket key
    //（remote_path 语义与 list_directory 返回的 path 一致）。浏览器
    // 面向小文件（配置/文档），整读进内存复用既有 perform_s3_request
    //（SigV4 签名含 body sha256，凭据与匿名路径都与既有请求同源）
    // 云盘页从根目录上传时路径形如 "/x.bin"（current_path_ = "/" 拼
    // 接）——key 前导 '/' 归一掉，与 key 语义一致（UI-CLOUD-004）
    std::string key = remote_path;
    while (!key.empty() && key.front() == '/') {
        key.erase(key.begin());
    }
    if (key.empty() || key.back() == '/') {
        FALCON_LOG_ERROR("S3 upload: invalid object key");
        return false;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::path(local_path), ec)) {
        FALCON_LOG_ERROR("S3 upload: local file missing: {}", local_path);
        return false;
    }

    std::ifstream in(local_path, std::ios::binary);
    if (!in) {
        FALCON_LOG_ERROR("S3 upload: cannot open local file: {}", local_path);
        return false;
    }
    std::string content((std::istreambuf_iterator<char>(in)),
                        std::istreambuf_iterator<char>());

    const std::string url =
        p_impl_->build_s3_url(p_impl_->s3_url_.bucket, key);
    bool ok = false;
    (void)p_impl_->perform_s3_request("PUT", url, {}, content, nullptr, &ok);
    if (!ok) {
        FALCON_LOG_ERROR("S3 upload failed: {}", key);
    }
    return ok;
}

std::string S3Browser::get_current_directory() {
    return p_impl_->current_path_;
}

bool S3Browser::change_directory(const std::string& path) {
    p_impl_->current_path_ = p_impl_->normalize_path(path);
    return true;
}

std::string S3Browser::get_root_path() {
    return "/";
}

std::map<std::string, uint64_t> S3Browser::get_quota_info() {
    std::map<std::string, uint64_t> quota;

    // 获取存储桶配额信息
    std::string url = p_impl_->build_s3_url(p_impl_->s3_url_.bucket) + "?quota";
    std::string response = p_impl_->perform_s3_request("GET", url, {});

#ifndef FALCON_BROWSER_NO_JSON
    try {
        if (!response.empty()) {
            json json_response = json::parse(response);

            if (json_response.contains("Quota")) {
                auto quota_info = json_response["Quota"];
                if (quota_info.contains("StorageBytes")) {
                    quota["total"] = quota_info["StorageBytes"];
                }
            }
        }
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR("Failed to parse quota info: {}", e.what());
    }
#endif

    return quota;
}

} // namespace falcon