/**
 * @file cos_browser.cpp
 * @brief 腾讯云COS资源浏览器实现
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "../cloud_delete_scope.hpp"
#include <falcon/storage/cos_browser.hpp>
#include <falcon/detail/injection.hpp>
#include <falcon/storage/cloud_url_protocols.hpp>
#include <falcon/logger.hpp>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <sstream>
#include <algorithm>
#include <cctype>
#include <ctime>
#include <iomanip>
#include <cstring>
#include <openssl/hmac.h>
#include <openssl/sha.h>
#include <openssl/bio.h>
#include <openssl/buffer.h>
#include <openssl/evp.h>

#ifdef FALCON_BROWSER_NO_JSON
#pragma message "Warning: Compiling COS browser without JSON support. Some features may not work."
#endif

using json = nlohmann::json;

namespace falcon {

namespace {

size_t find_region_marker(const std::string& host) {
    constexpr const char* prefixes[] = {"-ap-", "-na-", "-eu-", "-sa-", "-af-"};
    size_t best = std::string::npos;
    for (const char* prefix : prefixes) {
        const size_t pos = host.rfind(prefix);
        if (pos != std::string::npos && (best == std::string::npos || pos > best)) {
            best = pos;
        }
    }
    return best;
}

} // namespace

// COSUrlParser 实现
COSUrl COSUrlParser::parse(const std::string& url) {
    using namespace cloud;

    if (url.empty()) {
        throw std::invalid_argument("Invalid COS URL: empty URL");
    }
    if (!starts_with_protocol(url, PROTOCOL_COS)) {
        throw std::invalid_argument("Invalid COS URL: missing cos:// protocol");
    }

    COSUrl cos_url;
    const size_t host_start = PROTOCOL_COS.size();
    const size_t path_start = url.find('/', host_start);
    const std::string host = path_start == std::string::npos
        ? url.substr(host_start)
        : url.substr(host_start, path_start - host_start);

    if (host.empty()) {
        throw std::invalid_argument("Invalid COS URL: missing host");
    }
    if (!host.empty() && host.back() == '-') {
        throw std::invalid_argument("Invalid COS URL: missing region");
    }

    const size_t region_marker = find_region_marker(host);
    if (region_marker != std::string::npos) {
        cos_url.bucket = host.substr(0, region_marker);
        cos_url.region = host.substr(region_marker + 1);
    } else {
        cos_url.bucket = host;
    }

    if (path_start != std::string::npos) {
        cos_url.key = url.substr(path_start + 1);
    }

    if (!cos_url.region.empty() && cos_url.bucket.find('-') == std::string::npos &&
        !cos_url.bucket.empty() &&
        std::all_of(cos_url.bucket.begin(), cos_url.bucket.end(), ::isdigit) &&
        !cos_url.key.empty()) {
        const size_t slash_pos = cos_url.key.find('/');
        const std::string bucket_suffix = slash_pos == std::string::npos
            ? cos_url.key
            : cos_url.key.substr(0, slash_pos);
        if (!bucket_suffix.empty()) {
            cos_url.bucket += "-" + bucket_suffix;
            cos_url.key = slash_pos == std::string::npos ? std::string() : cos_url.key.substr(slash_pos + 1);
        }
    }

    return cos_url;
}

/**
 * @brief COS浏览器实现细节
 */
class COSBrowser::Impl {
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

    std::string build_cos_url(const std::string& bucket, const std::string& key = "") {
        // 自定义 endpoint（携带 scheme，如 Mock/私有化网关）走 path-style：
        // endpoint/bucket/key；否则官方虚拟主机域名
        if (cos_url_.endpoint.rfind("http://", 0) == 0 ||
            cos_url_.endpoint.rfind("https://", 0) == 0) {
            std::string url = cos_url_.endpoint;
            if (url.back() == '/') {
                url.pop_back();
            }
            url += "/" + bucket;
            if (!config_.app_id.empty()) {
                url += "-" + config_.app_id;
            }
            if (!key.empty()) {
                url += "/" + encode_key(key);
            }
            return url;
        }

        // COS服务域名格式: {bucket}-{app_id}.cos.{region}.myqcloud.com
        std::string url = "https://" + bucket;
        if (!config_.app_id.empty()) {
            url += "-" + config_.app_id;
        }
        url += ".cos." + cos_url_.region + ".myqcloud.com";

        if (!key.empty()) {
            url += "/" + encode_key(key);
        }
        return url;
    }

    /// 对象 key 编码：逐段编码、保留 '/'（url_encode 会把 '/' 编成 %2F，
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

    std::string generate_cos_signature(const std::string& method,
                                       const std::string& uri,
                                       const std::map<std::string, std::string>& headers,
                                       const std::string& query_string,
                                       const std::string& body,
                                       const std::string& timestamp) {
        // COS签名算法版本3 (TC3-HMAC-SHA256)
        std::string date = get_date(timestamp);

        // 1. 拼接CanonicalRequest
        std::string canonical_headers;
        std::string signed_headers;

        // 添加默认headers（键统一小写：canonical 与 SignedHeaders 均要求
        // 小写，原 at(小写键) 查原大小写 map，对含大写键的请求必抛
        // out_of_range）
        std::map<std::string, std::string> all_headers;
        for (const auto& [key, value] : headers) {
            std::string lower_key = key;
            std::transform(lower_key.begin(), lower_key.end(), lower_key.begin(), ::tolower);
            all_headers[lower_key] = value;
        }
        all_headers["host"] = get_host_from_url(build_cos_url(cos_url_.bucket));
        all_headers["x-tc-action"] = get_cos_action(method, query_string);
        all_headers["x-tc-timestamp"] = timestamp;

        // 构建canonical headers（map 有序且键已小写）
        std::vector<std::string> header_keys;
        header_keys.reserve(all_headers.size());
        for (const auto& [key, value] : all_headers) {
            header_keys.push_back(key);
        }

        for (const auto& key : header_keys) {
            canonical_headers += key + ":" + all_headers.at(key) + "\n";
            if (!signed_headers.empty()) {
                signed_headers += ";";
            }
            signed_headers += key;
        }

        std::string canonical_request =
            method + "\n" +
            uri + "\n" +
            query_string + "\n" +
            canonical_headers + "\n" +
            signed_headers + "\n" +
            sha256_hex(body);

        // 2. 拼接StringToSign
        std::string algorithm = "TC3-HMAC-SHA256";
        std::string credential_scope = date + "/" + cos_url_.region + "/cos/tc3_request";
        std::string hashed_canonical_request = sha256_hex(canonical_request);

        std::string string_to_sign =
            algorithm + "\n" +
            timestamp + "\n" +
            credential_scope + "\n" +
            hashed_canonical_request;

        // 3. 计算签名
        std::string secret_date = hmac_sha256_hex("TC3" + config_.secret_key, date);
        std::string secret_service = hmac_sha256_hex(secret_date, cos_url_.region);
        std::string secret_signing = hmac_sha256_hex(secret_service, "cos");
        std::string signature = hmac_sha256_hex(secret_signing, string_to_sign);

        // 4. 拼接Authorization
        std::string authorization =
            algorithm + " " +
            "Credential=" + config_.secret_id + "/" + credential_scope + ", " +
            "SignedHeaders=" + signed_headers + ", " +
            "Signature=" + signature;

        return authorization;
    }

    std::string perform_cos_request(
        const std::string& method,
        const std::string& url,
        const std::map<std::string, std::string>& headers = {},
        const std::string& query_string = "",
        const std::string& body = "",
        std::map<std::string, std::string>* response_headers = nullptr,
        bool* ok = nullptr) {

        // 取 URL 的 path 部分参与签名——原 find('/')+bucket+7 偏移算术
        // 假设固定布局，host/port 长度不同即算错位置，甚至 substr 越界
        // 抛 out_of_range（端口个位数即触达）
        size_t scheme_end = url.find("://");
        size_t path_start =
            scheme_end == std::string::npos ? std::string::npos : url.find('/', scheme_end + 3);
        std::string uri = path_start == std::string::npos ? "/" : url.substr(path_start);
        // 虚拟主机域名下 path 不含 bucket，规范资源须以 /bucket 开头。
        // 仅对官方域名做前缀启发式：path-style（自定义 endpoint）的
        // path 恒以 /bucket 开头，无须判断；对官方域名按前缀判断会把
        // "key 以 bucket 名开头"（bucket=docs, key=docs/f.txt →
        // /docs/f.txt）误判为已含 bucket 而漏前缀，签名必错。
        // path-style 判定与 build_cos_url 的分支同构（endpoint 携带
        // scheme；endpoint 无 scheme 时同样走官方域名）
        const bool path_style = cos_url_.endpoint.rfind("http://", 0) == 0 ||
                                cos_url_.endpoint.rfind("https://", 0) == 0;
        if (!path_style && uri.rfind("/" + cos_url_.bucket, 0) != 0) {
            uri = "/" + cos_url_.bucket + uri;
        }

        // TC3 signs x-tc-action and x-tc-timestamp; both must also be sent or
        // the server recomputes a different signature and rejects the request.
        const std::string timestamp = std::to_string(time(nullptr));
        std::string authorization =
            generate_cos_signature(method, uri, headers, query_string, body, timestamp);

        // 准备请求头
        std::map<std::string, std::string> request_headers = headers;
        request_headers["Authorization"] = authorization;
        request_headers["x-tc-action"] = get_cos_action(method, query_string);
        request_headers["x-tc-timestamp"] = timestamp;

        // 设置请求头
        curl_slist* header_list = nullptr;
        for (const auto& [key, value] : request_headers) {
            std::string header = key + ": " + value;
            header_list = curl_slist_append(header_list, header.c_str());
        }

        if (header_list) {
            curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, header_list);
        }

        // 列举等请求的查询串此前从未拼到 URL 上（只进了签名）——prefix/
        // max-keys 等参数从未真正发到服务端；统一在此追加
        std::string full_url = url;
        if (!query_string.empty()) {
            full_url += (full_url.find('?') == std::string::npos ? "?" : "&") + query_string;
        }

        curl_easy_setopt(curl_, CURLOPT_URL, full_url.c_str());
        if (method == "HEAD") {
            // CURLOPT_NOBODY 才是真正的 HEAD：CUSTOMREQUEST 只改请求行方法
            // 字符串、响应仍按 GET 处理，且 handle 复用时残留会覆盖 NOBODY
            // 的方法切换——二者必须互斥清设
            curl_easy_setopt(curl_, CURLOPT_NOBODY, 1L);
            curl_easy_setopt(curl_, CURLOPT_CUSTOMREQUEST, nullptr);
        } else {
            curl_easy_setopt(curl_, CURLOPT_NOBODY, 0L);
            curl_easy_setopt(curl_, CURLOPT_CUSTOMREQUEST, method.c_str());
        }

        // 设置请求体（handle 复用：空 body 请求清除先前残留）
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDS,
                         body.empty() ? nullptr : body.c_str());

        std::string response;
        curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response);

        // 响应头回传（HEAD 的元数据只在头部）
        std::map<std::string, std::string> header_map;
        curl_easy_setopt(curl_, CURLOPT_HEADERFUNCTION, HeaderCallback);
        curl_easy_setopt(curl_, CURLOPT_HEADERDATA, &header_map);

        // 连接与传输超时，防止 TLS 握手等场景无限挂起
        curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl_, CURLOPT_TIMEOUT, 30L);

        CURLcode res = curl_easy_perform(curl_);

        if (header_list) {
            curl_slist_free_all(header_list);
        }

        if (response_headers) {
            *response_headers = std::move(header_map);
        }

        // HTTP 层失败（4xx/5xx）同样视为请求失败：成功与否不能只看传输
        // 结果，COS 用状态码表达对象不存在/权限不足等业务错误
        long status = 0;
        curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &status);
        const bool request_ok = (res == CURLE_OK) && status >= 200 && status < 400;
        if (ok) {
            *ok = request_ok;
        }

        if (!request_ok) {
            if (res != CURLE_OK) {
                FALCON_LOG_ERROR_STREAM("COS request failed: " << curl_easy_strerror(res));
            } else {
                FALCON_LOG_ERROR_STREAM("COS request failed with HTTP status " << status);
            }
            return "";
        }

        return response;
    }

    std::string get_cos_action(const std::string& method,
                               const std::string& query_string) {
        // 根据不同的API路径返回对应的Action（列举请求的 list-type 在
        // query_string 里——uri 是纯 path，按 uri 判断该分支永不可达）
        if (method == "GET" && query_string.find("list-type") != std::string::npos) {
            return "ListObjects";
        } else if (method == "HEAD") {
            return "HeadObject";
        } else if (method == "PUT") {
            return "PutObject";
        } else if (method == "DELETE") {
            return "DeleteObject";
        }
        return "CosCommonRequest";
    }

    RemoteResource parse_cos_object(const json& obj, [[maybe_unused]] const ListOptions& options) {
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

        res.type = ResourceType::File;

        return res;
    }

    bool apply_filter(const RemoteResource& res, const ListOptions& options) {
        if (!options.show_hidden && res.name[0] == '.') {
            return false;
        }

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
        }
    }

    std::string get_date(const std::string& timestamp) {
        time_t ts = static_cast<time_t>(std::stoul(timestamp));
        struct tm timeinfo{};
#ifdef _WIN32
        gmtime_s(&timeinfo, &ts);
#else
        gmtime_r(&ts, &timeinfo);
#endif
        char buffer[11];
        strftime(buffer, sizeof(buffer), "%Y-%m-%d", &timeinfo);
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

    std::string sha256_hex(const std::string& data) {
        // 使用 OpenSSL 3.0 EVP API（注入命中时短路真实调用，避免已创建
        // ctx 在失败路径泄漏）
        EVP_MD_CTX* mdctx =
            detail::inject_failure(detail::InjectPoint::CosShaCtxNew)
                ? nullptr
                : EVP_MD_CTX_new();
        if (!mdctx) {
            return "";
        }

        const EVP_MD* md = EVP_sha256();
        if (detail::inject_failure(detail::InjectPoint::CosShaDigestInit) ||
            EVP_DigestInit_ex(mdctx, md, nullptr) != 1) {
            EVP_MD_CTX_free(mdctx);
            return "";
        }

        if (detail::inject_failure(detail::InjectPoint::CosShaDigestUpdate) ||
            EVP_DigestUpdate(mdctx, data.c_str(), data.length()) != 1) {
            EVP_MD_CTX_free(mdctx);
            return "";
        }

        unsigned char hash[EVP_MAX_MD_SIZE];
        unsigned int hash_len = 0;
        if (detail::inject_failure(detail::InjectPoint::CosShaDigestFinal) ||
            EVP_DigestFinal_ex(mdctx, hash, &hash_len) != 1) {
            EVP_MD_CTX_free(mdctx);
            return "";
        }

        EVP_MD_CTX_free(mdctx);

        std::ostringstream ss;
        ss << std::hex;
        for (unsigned int i = 0; i < hash_len; i++) {
            ss << std::setw(2) << std::setfill('0') << static_cast<int>(hash[i]);
        }
        return ss.str();
    }

    std::string hmac_sha256_hex(const std::string& key, const std::string& data) {
        unsigned char hash[EVP_MAX_MD_SIZE];
        unsigned int hash_len;

        HMAC(EVP_sha256(), key.c_str(), static_cast<int>(key.length()),
             (unsigned char*)data.c_str(), data.length(),
             hash, &hash_len);

        std::ostringstream ss;
        ss << std::hex;
        for (unsigned int i = 0; i < hash_len; i++) {
            ss << std::setw(2) << std::setfill('0') << static_cast<int>(hash[i]);
        }
        return ss.str();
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
    COSConfig config_;
    COSUrl cos_url_;
    std::string current_path_;
};

// COSBrowser 公共接口实现
COSBrowser::COSBrowser() : p_impl_(std::make_unique<Impl>()) {}

COSBrowser::~COSBrowser() = default;

std::string COSBrowser::get_name() const {
    return "腾讯云COS";
}

std::vector<std::string> COSBrowser::get_supported_protocols() const {
    return {"cos", "tencent", "qcloud"};
}

bool COSBrowser::can_handle(const std::string& url) const {
    return url.find("cos://") == 0 ||
           url.find("tencent://") == 0 ||
           url.find(".cos.") != std::string::npos ||
           url.find("myqcloud.com") != std::string::npos;
}

bool COSBrowser::connect(const std::string& url,
                         const std::map<std::string, std::string>& options) {
    // 解析COS URL
    p_impl_->cos_url_ = COSUrlParser::parse(url);

    // 设置认证信息
    auto it = options.find("secret_id");
    if (it != options.end()) {
        p_impl_->config_.secret_id = it->second;
    }

    it = options.find("secret_key");
    if (it != options.end()) {
        p_impl_->config_.secret_key = it->second;
    }

    it = options.find("region");
    if (it != options.end()) {
        p_impl_->cos_url_.region = it->second;
    }

    it = options.find("app_id");
    if (it != options.end()) {
        p_impl_->config_.app_id = it->second;
        p_impl_->cos_url_.app_id = it->second;
    }

    it = options.find("token");
    if (it != options.end()) {
        p_impl_->config_.token = it->second;
    }

    it = options.find("endpoint");
    if (it != options.end()) {
        p_impl_->cos_url_.endpoint = it->second;
    }

    // 测试连接
    std::string test_url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket);
    bool ok = false;
    p_impl_->perform_cos_request("GET", test_url, {}, "max-keys=1", "", nullptr, &ok);

    return ok;
}

void COSBrowser::disconnect() {
    // COS是无状态协议
}

std::vector<RemoteResource> COSBrowser::list_directory(
    const std::string& path,
    const ListOptions& options) {

    std::vector<RemoteResource> resources;

    // 构建List Objects请求
    std::string url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket);
    std::string query_string = "list-type=2";

    if (!path.empty() && path != "/") {
        query_string += "&prefix=" + p_impl_->url_encode(path);
        if (path.empty() || path.back() != '/') {
            query_string += "/";
        }
    }

    query_string += "&max-keys=" + std::to_string(options.include_metadata ? 1000 : 100);

    // 发送请求
    std::string response = p_impl_->perform_cos_request("GET", url, {}, query_string);

    if (response.empty()) {
        FALCON_LOG_ERROR_STREAM("Failed to list COS directory");
        return resources;
    }

    // 解析响应
#ifndef FALCON_BROWSER_NO_JSON
    try {
        json json_response = json::parse(response);

        if (json_response.contains("Contents")) {
            for (const auto& obj : json_response["Contents"]) {
                RemoteResource res = p_impl_->parse_cos_object(obj, options);
                if (p_impl_->apply_filter(res, options)) {
                    resources.push_back(res);
                }
            }
        }

        // 处理CommonPrefixes（子目录）
        if (json_response.contains("CommonPrefixes")) {
            for (const auto& prefix : json_response["CommonPrefixes"]) {
                std::string prefix_name = prefix["Prefix"];
                if (prefix_name.back() == '/') {
                    prefix_name = prefix_name.substr(0, prefix_name.length() - 1);
                }

                RemoteResource dir_res;
                dir_res.name = prefix_name.substr(prefix_name.find_last_of('/') + 1);
                dir_res.path = prefix_name;
                dir_res.type = ResourceType::Directory;

                if (p_impl_->apply_filter(dir_res, options)) {
                    resources.push_back(dir_res);
                }
            }
        }

    } catch (const std::exception& e) {
        FALCON_LOG_ERROR_STREAM("Failed to parse COS response: " << e.what());
    }
#endif

    // 排序
    p_impl_->sort_resources(resources, options);

    return resources;
}

RemoteResource COSBrowser::get_resource_info(const std::string& path) {
    RemoteResource info;

    // 使用HEAD请求获取对象信息
    std::string url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket, path);

    // HEAD 无响应体，成功与否看状态码（原条件恒真——对象不存在也报
    // "存在"）；元数据在响应头里回传
    std::map<std::string, std::string> response_headers;
    bool ok = false;
    p_impl_->perform_cos_request("HEAD", url, {}, "", "", &response_headers, &ok);

    if (ok) {
        info.path = path;
        info.name = path.substr(path.find_last_of('/') + 1);
        info.type = ResourceType::File;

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

bool COSBrowser::create_directory(const std::string& path, [[maybe_unused]] bool recursive) {
    // COS使用PUT操作创建目录对象
    std::string dir_path = path;
    if (dir_path.empty() || dir_path.back() != '/') {
        dir_path += "/";
    }

    std::string url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket, dir_path);
    std::map<std::string, std::string> headers;
    headers["Content-Type"] = "application/x-directory";
    headers["x-cos-meta-type"] = "directory";

    // COS 的写操作成功响应通常无响应体（204 No Content），按请求结果判定
    bool ok = false;
    p_impl_->perform_cos_request("PUT", url, headers, "", "", nullptr, &ok);

    return ok;
}

bool COSBrowser::remove(const std::string& path, bool recursive) {
    if (recursive && !falcon::storage::detail::safe_delete_key(path)) return false;
    std::string url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket, path);

    if (recursive) {
        // 递归删除需要先列出所有对象并删除
        ListOptions options;
        options.recursive = true;
        auto resources = list_directory(path, options);

        for (const auto& res : resources) {
            if (!falcon::storage::detail::delete_child(path, res.path)) continue;
            if (!res.is_directory()) {
                std::string obj_url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket, res.path);
                p_impl_->perform_cos_request("DELETE", obj_url);
            }
        }
    }

    // 删除指定路径（对象不存在的 204 仍算成功，网络/权限失败如实返回 false）
    bool ok = false;
    p_impl_->perform_cos_request("DELETE", url, {}, "", "", nullptr, &ok);

    return ok;
}

bool COSBrowser::rename(const std::string& old_path, const std::string& new_path) {
    // COS不支持直接重命名，需要复制然后删除
    if (copy(old_path, new_path)) {
        return remove(old_path);
    }
    return false;
}

bool COSBrowser::copy(const std::string& source_path, const std::string& dest_path) {
    std::string url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket, dest_path);
    std::map<std::string, std::string> headers;
    headers["x-cos-copy-source"] = "/" + p_impl_->cos_url_.bucket + "/" + source_path;

    bool ok = false;
    p_impl_->perform_cos_request("PUT", url, headers, "", "", nullptr, &ok);

    return ok;
}

bool COSBrowser::exists(const std::string& path) {
    RemoteResource info = get_resource_info(path);
    return !info.name.empty();
}

std::string COSBrowser::get_current_directory() {
    return p_impl_->current_path_;
}

bool COSBrowser::change_directory(const std::string& path) {
    p_impl_->current_path_ = path;
    return true;
}

std::string COSBrowser::get_root_path() {
    return "/";
}

std::map<std::string, uint64_t> COSBrowser::get_quota_info() {
    std::map<std::string, uint64_t> quota;

    // COS不直接提供配额信息
    // 可以通过GetBucketStatistics API获取统计信息
    std::string url = p_impl_->build_cos_url(p_impl_->cos_url_.bucket);
    std::string response = p_impl_->perform_cos_request("GET", url, {}, "statistics");

#ifndef FALCON_BROWSER_NO_JSON
    try {
        if (!response.empty()) {
            json json_response = json::parse(response);
            if (json_response.contains("Size")) {
                quota["used"] = json_response["Size"];
            }
            if (json_response.contains("Count")) {
                quota["object_count"] = json_response["Count"];
            }
        }
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR_STREAM("Failed to parse quota info: " << e.what());
    }
#endif

    return quota;
}

} // namespace falcon
