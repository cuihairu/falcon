/**
 * @file kodo_browser.cpp
 * @brief Qiniu Kodo resource browser implementation
 * @author Falcon Team
 * @date 2025-12-21
 */

#include "../cloud_delete_scope.hpp"
#include <falcon/storage/kodo_browser.hpp>
#include <falcon/detail/injection.hpp>
#include <falcon/storage/cloud_url_protocols.hpp>
#include <falcon/logger.hpp>
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <sstream>
#include <algorithm>
#include <ctime>
#include <iomanip>
#include <climits>
#include <cstdlib>
#include <cstring>
#include <openssl/hmac.h>
#include <openssl/bio.h>
#include <openssl/buffer.h>
#include <openssl/evp.h>

#ifdef FALCON_BROWSER_NO_JSON
#pragma message "Warning: Compiling Kodo browser without JSON support. Some features may not work."
#endif

using json = nlohmann::json;

namespace falcon {

// KodoUrlParser implementation
KodoUrl KodoUrlParser::parse(const std::string& url) {
    using namespace cloud;

    KodoUrl kodo_url;

    // Check supported protocols (qn:// is synonymous with kodo/qiniu: both can_handle
    // and get_supported_protocols accept it, so a parse rejection would leak
    // std::invalid_argument out of the public connect() API)
    std::string_view protocol;
    if (starts_with_protocol(url, PROTOCOL_KODO)) {
        protocol = PROTOCOL_KODO;
    } else if (starts_with_protocol(url, PROTOCOL_QINIU)) {
        protocol = PROTOCOL_QINIU;
    } else if (starts_with_protocol(url, PROTOCOL_QN)) {
        protocol = PROTOCOL_QN;
    } else {
        throw std::invalid_argument(
            "Invalid Kodo URL: missing kodo:// or qiniu:// or qn:// protocol");
    }

    // Derive the offset from the protocol constant instead of a magic number
    size_t bucket_start = protocol.size();
    if (url.size() == bucket_start) {
        throw std::invalid_argument("Invalid Kodo URL: missing bucket");
    }
    size_t bucket_end = url.find('/', bucket_start);

    if (bucket_end == std::string::npos) {
        kodo_url.bucket = url.substr(bucket_start);
    } else {
        kodo_url.bucket = url.substr(bucket_start, bucket_end - bucket_start);
        kodo_url.key = url.substr(bucket_end + 1);
    }

    return kodo_url;
}

/**
 * @brief KodoBrowser implementation details
 */
class KodoBrowser::Impl {
public:
    Impl() {
        // Short-circuit the real call on injection to avoid leaking a created handle on throw
        curl_ = detail::inject_failure(detail::InjectPoint::CurlEasyInit)
                    ? nullptr
                    : curl_easy_init();
        if (!curl_) {
            throw std::runtime_error("Failed to initialize CURL");
        }
        // Bound metadata requests so an unreachable DNS/endpoint fails fast
        // instead of blocking workers indefinitely (curl has no default timeout).
        curl_easy_setopt(curl_, CURLOPT_CONNECTTIMEOUT_MS, 5000L);
        curl_easy_setopt(curl_, CURLOPT_TIMEOUT_MS, 15000L);
    }

    ~Impl() {
        if (curl_) {
            curl_easy_cleanup(curl_);
        }
    }

    std::string build_api_url(const std::string& path) {
        // A custom endpoint (with scheme, e.g. mock or private gateway) overrides the official domain;
        // rs and rsf APIs are distinguished by path and share the same endpoint
        if (config_.endpoint.rfind("http://", 0) == 0 ||
            config_.endpoint.rfind("https://", 0) == 0) {
            std::string url = config_.endpoint;
            if (url.back() == '/') {
                url.pop_back();
            }
            if (!path.empty()) {
                url += path[0] == '/' ? path : "/" + path;
            }
            return url;
        }

        // Qiniu API base URL
        std::string url = config_.use_https ? "https://" : "http://";
        url += "rs.qbox.me";

        if (!path.empty()) {
            if (path[0] != '/') {
                url += "/";
            }
            url += path;
        }

        return url;
    }

    std::string build_rsf_url(const std::string& path) {
        // Custom endpoint takes precedence (same as build_api_url)
        if (config_.endpoint.rfind("http://", 0) == 0 ||
            config_.endpoint.rfind("https://", 0) == 0) {
            std::string url = config_.endpoint;
            if (url.back() == '/') {
                url.pop_back();
            }
            if (!path.empty()) {
                url += path[0] == '/' ? path : "/" + path;
            }
            return url;
        }

        // Qiniu RSF API base URL (used for listing)
        std::string url = config_.use_https ? "https://" : "http://";
        url += "rsf.qbox.me";

        if (!path.empty()) {
            if (path[0] != '/') {
                url += "/";
            }
            url += path;
        }

        return url;
    }

    std::string encode_base64_url(const std::string& str) {
        // Base64 URL-safe encoding
        if (str.length() > static_cast<std::size_t>(INT_MAX)) {
            FALCON_LOG_ERROR_STREAM("Base64 输入过大，无法传递给 OpenSSL BIO_write");
            return "";
        }
        BIO* b64 = BIO_new(BIO_f_base64());
        // No trailing newline (by default BIO appends '\n', which makes curl report
        // "bad/illegal format" when concatenated into a URL)
        BIO_set_flags(b64, BIO_FLAGS_BASE64_NO_NL);
        BIO* bmem = BIO_new(BIO_s_mem());
        b64 = BIO_push(b64, bmem);
        BIO_write(b64, str.c_str(), static_cast<int>(str.length()));
        BIO_flush(b64);

        BUF_MEM* bptr;
        BIO_get_mem_ptr(b64, &bptr);

        std::string result(bptr->data, bptr->length);
        BIO_free_all(b64);

        // Strip padding and translate characters
        while (!result.empty() && result.back() == '=') {
            result.pop_back();
        }
        std::replace(result.begin(), result.end(), '+', '-');
        std::replace(result.begin(), result.end(), '/', '_');

        return result;
    }

    std::string generate_qiniu_token(const std::string& url, const std::string& body = "") {
        // Generate the Qiniu authorization token
        std::string timestamp = std::to_string(time(nullptr));
        std::string nonce = generate_random_string(16);

        // Build the string to sign
        std::string sign_str = url + "\n" + body;

        // HMAC-SHA1 signature
        unsigned char hmac[EVP_MAX_MD_SIZE];
        unsigned int hmac_len;
        if (config_.secret_key.length() > static_cast<std::size_t>(INT_MAX)) {
            FALCON_LOG_ERROR_STREAM("secret_key 过长，无法传递给 OpenSSL HMAC");
            return "";
        }
        HMAC(EVP_sha1(), config_.secret_key.c_str(), static_cast<int>(config_.secret_key.length()),
             (unsigned char*)sign_str.c_str(), sign_str.length(),
             hmac, &hmac_len);

        // Base64-encode the signature
        BIO* b64 = BIO_new(BIO_f_base64());
        BIO* bmem = BIO_new(BIO_s_mem());
        b64 = BIO_push(b64, bmem);
        if (hmac_len > static_cast<unsigned int>(INT_MAX)) {
            FALCON_LOG_ERROR_STREAM("HMAC 输出过大，无法传递给 OpenSSL BIO_write");
            BIO_free_all(b64);
            return "";
        }
        BIO_write(b64, hmac, static_cast<int>(hmac_len));
        BIO_flush(b64);

        BUF_MEM* bptr;
        BIO_get_mem_ptr(b64, &bptr);
        std::string encoded_sign(bptr->data, bptr->length - 1);
        BIO_free_all(b64);

        // Assemble the token
        std::string token = "Qiniu " + config_.access_key + ":" + encoded_sign;
        return token;
    }

    std::string perform_kodo_request(
        const std::string& method,
        const std::string& url,
        const std::string& body = "",
        bool /*is_rsf*/ = false,
        std::map<std::string, std::string>* response_headers = nullptr,
        bool* ok = nullptr) {

        curl_easy_setopt(curl_, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl_, CURLOPT_CUSTOMREQUEST, method.c_str());

        // Generate the authorization token
        std::string token = generate_qiniu_token(url, body);

        // Set request headers
        curl_slist* header_list = nullptr;
        std::string auth_header = "Authorization: " + token;
        header_list = curl_slist_append(header_list, auth_header.c_str());
        header_list = curl_slist_append(header_list, "Content-Type: application/json");

        if (header_list) {
            curl_easy_setopt(curl_, CURLOPT_HTTPHEADER, header_list);
        }

        // Request body (handle reuse: clear leftovers on empty-body requests).
        // An explicit zero POSTFIELDSIZE keeps GET/stat requests from being sent
        // as an unterminated chunked body (which hangs on HTTP proxies).
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDS,
                         body.empty() ? nullptr : body.c_str());
        curl_easy_setopt(curl_, CURLOPT_POSTFIELDSIZE,
                         static_cast<long>(body.size()));

        std::string response;
        curl_easy_setopt(curl_, CURLOPT_WRITEFUNCTION, WriteCallback);
        curl_easy_setopt(curl_, CURLOPT_WRITEDATA, &response);

        // Return response headers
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

        // Treat HTTP 4xx/5xx as failure: Qiniu delete/copy return 200 with an empty body
        // on success, so a non-empty body is not a valid success criterion
        long status = 0;
        curl_easy_getinfo(curl_, CURLINFO_RESPONSE_CODE, &status);
        const bool request_ok = (res == CURLE_OK) && status >= 200 && status < 400;
        if (ok) {
            *ok = request_ok;
        }

        if (!request_ok) {
            if (res != CURLE_OK) {
                FALCON_LOG_ERROR_STREAM("Kodo request failed: " << curl_easy_strerror(res));
            } else {
                FALCON_LOG_ERROR_STREAM("Kodo request failed with HTTP status " << status);
            }
            return "";
        }

        return response;
    }

    RemoteResource parse_kodo_object(const json& obj, const ListOptions& options) {
        (void)options;
        RemoteResource res;

        if (obj.contains("key")) {
            std::string key = obj["key"];
            res.name = key.substr(key.find_last_of('/') + 1);
            res.path = key;
        }

        if (obj.contains("fsize")) {
            res.size = obj["fsize"];
        }

        if (obj.contains("putTime")) {
            int64_t put_time = obj["putTime"];
            time_t timestamp = put_time / 10000; // Convert to seconds
            res.modified_time = std::to_string(timestamp);
        }

        if (obj.contains("hash")) {
            res.etag = obj["hash"];
        }

        if (obj.contains("mimeType")) {
            res.mime_type = obj["mimeType"];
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

    std::string generate_random_string(size_t length) {
        const char charset[] = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789";
        std::string result;
        result.reserve(length);

        for (size_t i = 0; i < length; ++i) {
            const std::size_t idx =
                static_cast<std::size_t>(std::rand()) % (sizeof(charset) - 1);
            result += charset[idx];
        }

        return result;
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

    static size_t WriteCallback(void* contents, size_t size, size_t nmemb, std::string* userp) {
        userp->append((char*)contents, size * nmemb);
        return size * nmemb;
    }

    static size_t HeaderCallback(void* contents, size_t size, size_t nmemb, void* userp) {
        auto* headers = static_cast<std::map<std::string, std::string>*>(userp);
        std::string line(static_cast<char*>(contents), size * nmemb);
        // Strip line terminators
        while (!line.empty() && (line.back() == '\r' || line.back() == '\n')) {
            line.pop_back();
        }
        const auto colon = line.find(':');
        if (colon != std::string::npos && colon > 0) {
            std::string key = line.substr(0, colon);
            std::string value = line.substr(colon + 1);
            // Trim leading whitespace from values (HTTP allows ": value")
            size_t begin = value.find_first_not_of(" \t");
            value = (begin == std::string::npos) ? "" : value.substr(begin);
            (*headers)[key] = value;
        }
        return size * nmemb;
    }

    CURL* curl_;
    KodoConfig config_;
    KodoUrl kodo_url_;
    std::string current_path_;
};

// KodoBrowser public interface implementation
KodoBrowser::KodoBrowser() : p_impl_(std::make_unique<Impl>()) {}

KodoBrowser::~KodoBrowser() = default;

std::string KodoBrowser::get_name() const {
    return "七牛云Kodo";
}

std::vector<std::string> KodoBrowser::get_supported_protocols() const {
    return {"kodo", "qiniu", "qn"};
}

bool KodoBrowser::can_handle(const std::string& url) const {
    return url.find("kodo://") == 0 ||
           url.find("qiniu://") == 0 ||
           url.find("qn://") == 0;
}

bool KodoBrowser::connect(const std::string& url,
                         const std::map<std::string, std::string>& options) {
    // Parse the Kodo URL
    p_impl_->kodo_url_ = KodoUrlParser::parse(url);

    // Set credentials
    auto it = options.find("access_key");
    if (it != options.end()) {
        p_impl_->config_.access_key = it->second;
    }

    it = options.find("secret_key");
    if (it != options.end()) {
        p_impl_->config_.secret_key = it->second;
    }

    it = options.find("domain");
    if (it != options.end()) {
        p_impl_->config_.domain = it->second;
    }

    it = options.find("https");
    if (it != options.end()) {
        p_impl_->config_.use_https = (it->second == "true" || it->second == "1");
    }

    it = options.find("endpoint");
    if (it != options.end()) {
        p_impl_->config_.endpoint = it->second;
    }

    // Probe the connection
    std::string test_url = p_impl_->build_api_url("stat/" +
        p_impl_->encode_base64_url(p_impl_->kodo_url_.bucket + ":test"));
    bool ok = false;
    p_impl_->perform_kodo_request("GET", test_url, "", false, nullptr, &ok);

    // Qiniu returns JSON even for missing objects, so a successful request means reachable
    return ok;
}

void KodoBrowser::disconnect() {
    // Kodo is stateless
}

std::vector<RemoteResource> KodoBrowser::list_directory(
    const std::string& path,
    const ListOptions& options) {

    std::vector<RemoteResource> resources;

    // Build the list request
    std::string list_url = p_impl_->build_rsf_url("list");

    // Build the request body (rsf /list takes the plain bucket name; the
    // base64url form is only for /stat and /delete entry paths).
    json request_body = {
        {"bucket", p_impl_->kodo_url_.bucket}
    };

    if (!path.empty() && path != "/") {
        request_body["prefix"] = path;
        if (path.empty() || path.back() != '/') {
            request_body["prefix"] = path + "/";
        }
    }

    if (options.include_metadata) {
        request_body["limit"] = 1000;
    } else {
        request_body["limit"] = 100;
    }

    std::string body = request_body.dump();
    bool ok = false;
    std::string response = p_impl_->perform_kodo_request("POST", list_url, body, true, nullptr, &ok);

    if (!ok) {
        FALCON_LOG_ERROR_STREAM("Failed to list Kodo directory");
        return resources;
    }

    // Parse the response
#ifndef FALCON_BROWSER_NO_JSON
    try {
        json json_response = json::parse(response);

        if (json_response.contains("items")) {
            for (const auto& obj : json_response["items"]) {
                RemoteResource res = p_impl_->parse_kodo_object(obj, options);
                if (p_impl_->apply_filter(res, options)) {
                    resources.push_back(res);
                }
            }
        }

        // Handle directories (detected by '/' in the key): collect first, then insert -
        // inserting into the same vector while iterating can invalidate iterators on reallocation
        if (options.recursive) {
            std::vector<std::string> dir_names;
            std::map<std::string, bool> seen;
            for (const auto& res : resources) {
                size_t slash_pos = res.path.find('/');
                if (slash_pos != std::string::npos && slash_pos > 0) {
                    std::string dir_name = res.path.substr(0, slash_pos);
                    if (seen.find(dir_name) == seen.end()) {
                        seen[dir_name] = true;
                        dir_names.push_back(dir_name);
                    }
                }
            }
            for (const auto& dir_name : dir_names) {
                RemoteResource dir_res;
                dir_res.name = dir_name;
                dir_res.path = dir_name;
                dir_res.type = ResourceType::Directory;
                if (p_impl_->apply_filter(dir_res, options)) {
                    resources.insert(resources.begin(), dir_res);
                }
            }
        }

    } catch (const std::exception& e) {
        FALCON_LOG_ERROR_STREAM("Failed to parse Kodo response: " << e.what());
    }
#endif

    // Sort
    p_impl_->sort_resources(resources, options);

    return resources;
}

RemoteResource KodoBrowser::get_resource_info(const std::string& path) {
    RemoteResource info;

    // Fetch object metadata via the stat API
    std::string entry = p_impl_->kodo_url_.bucket + ":" + path;
    std::string entry_encoded = p_impl_->encode_base64_url(entry);
    std::string url = p_impl_->build_api_url("stat/" + entry_encoded);
    bool ok = false;
    std::string response = p_impl_->perform_kodo_request("GET", url, "", false, nullptr, &ok);

    if (ok) {
        info.path = path;
        info.name = path.substr(path.find_last_of('/') + 1);
        info.type = ResourceType::File;

#ifndef FALCON_BROWSER_NO_JSON
        try {
            json json_response = json::parse(response);
            if (json_response.contains("fsize")) {
                info.size = json_response["fsize"];
            }
            if (json_response.contains("hash")) {
                info.etag = json_response["hash"];
            }
            if (json_response.contains("putTime")) {
                int64_t put_time = json_response["putTime"];
                time_t timestamp = put_time / 10000;
                info.modified_time = std::to_string(timestamp);
            }
            if (json_response.contains("mimeType")) {
                info.mime_type = json_response["mimeType"];
            }
        } catch (const std::exception& e) {
            FALCON_LOG_ERROR_STREAM("Failed to parse stat response: " << e.what());
        }
#endif
    }

    return info;
}

bool KodoBrowser::create_directory(const std::string& path, bool recursive) {
    (void)recursive;
    // Qiniu has no real directories; an empty object simulates one
    std::string dir_path = path;
    if (dir_path.empty() || dir_path.back() != '/') {
        dir_path += "/";
    }

    // Create an empty object as the directory marker
    std::string url = p_impl_->build_rsf_url("put");
    json request_body = {
        {"bucket", p_impl_->kodo_url_.bucket},
        {"key", dir_path},
        {"overwrite", true}
    };

    // Qiniu normally requires an upload token; simplified here
    std::string body = request_body.dump();
    // Directory creation returns 200 + empty body, so judge by request status
    bool ok = false;
    p_impl_->perform_kodo_request("POST", url, body, true, nullptr, &ok);

    return ok;
}

bool KodoBrowser::remove(const std::string& path, bool recursive) {
    if (recursive && !falcon::storage::detail::safe_delete_key(path)) return false;
    std::string url = p_impl_->build_api_url("delete");

    if (recursive) {
        // Recursive delete first lists all objects and deletes them
        ListOptions options;
        options.recursive = true;
        auto resources = list_directory(path, options);

        for (const auto& res : resources) {
            if (!falcon::storage::detail::delete_child(path, res.path)) continue;
            if (!res.is_directory()) {
                json delete_body = {
                    {"bucket", p_impl_->kodo_url_.bucket},
                    {"key", res.path}
                };
                std::string delete_req = delete_body.dump();
                p_impl_->perform_kodo_request("POST", url, delete_req);
            }
        }
    }

    // Delete the given path
    json delete_body = {
        {"bucket", p_impl_->kodo_url_.bucket},
        {"key", path}
    };
    std::string body = delete_body.dump();
    // Delete returns 200 + empty body, so judge by request status
    bool ok = false;
    p_impl_->perform_kodo_request("POST", url, body, false, nullptr, &ok);

    return ok;
}

bool KodoBrowser::rename(const std::string& old_path, const std::string& new_path) {
    // Qiniu has no direct rename; copy then delete
    if (copy(old_path, new_path)) {
        return remove(old_path);
    }
    return false;
}

bool KodoBrowser::copy(const std::string& source_path, const std::string& dest_path) {
    std::string url = p_impl_->build_api_url("copy");

    json copy_body = {
        {"src_bucket", p_impl_->kodo_url_.bucket},
        {"src_key", source_path},
        {"dest_bucket", p_impl_->kodo_url_.bucket},
        {"dest_key", dest_path},
        {"force", true}
    };

    std::string body = copy_body.dump();
    bool ok = false;
    p_impl_->perform_kodo_request("POST", url, body, false, nullptr, &ok);

    return ok;
}

bool KodoBrowser::exists(const std::string& path) {
    RemoteResource info = get_resource_info(path);
    return !info.name.empty();
}

std::string KodoBrowser::get_current_directory() {
    return p_impl_->current_path_;
}

bool KodoBrowser::change_directory(const std::string& path) {
    p_impl_->current_path_ = path;
    return true;
}

std::string KodoBrowser::get_root_path() {
    return "/";
}

std::map<std::string, uint64_t> KodoBrowser::get_quota_info() {
    std::map<std::string, uint64_t> quota;

    // Qiniu quota information comes from the bucket statistics API
    std::string url = p_impl_->build_api_url("v2/domain/" + p_impl_->kodo_url_.bucket);
    std::string response = p_impl_->perform_kodo_request("GET", url);

#ifndef FALCON_BROWSER_NO_JSON
    try {
        if (!response.empty()) {
            json json_response = json::parse(response);
            if (json_response.contains("bytes")) {
                quota["used"] = json_response["bytes"];
            }
            if (json_response.contains("count")) {
                quota["object_count"] = json_response["count"];
            }
        }
    } catch (const std::exception& e) {
        FALCON_LOG_ERROR_STREAM("Failed to parse quota info: " << e.what());
    }
#endif

    return quota;
}

} // namespace falcon
