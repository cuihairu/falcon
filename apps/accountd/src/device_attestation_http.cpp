/**
 * @file device_attestation_http.cpp
 * @brief 设备声明验签的账号服务 HTTP 客户端（todo ACC-SRV-006 生产
 *        装配）：lookup（服务令牌查「该指纹是否 bound」）。
 *        独立编译单元，只依赖 libcurl + nlohmann_json，不进 Drogon。
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "falcon/accountd/device_attestation_verifier.hpp"

#include <curl/curl.h>
#include <nlohmann/json.hpp>

namespace falcon::accountd {

namespace {

using nlohmann::json;

struct HttpResult
{
    long status = 0;
    std::string body;
};

std::size_t append_body(char* data, std::size_t size, std::size_t nmemb,
                        void* user)
{
    static_cast<std::string*>(user)->append(data, size * nmemb);
    return size * nmemb;
}

/// POST JSON；传输失败/非 2xx 也可读 status（0 = 传输失败）
HttpResult post_json(const std::string& base_url, const std::string& path,
                     const json& body, long timeout_ms,
                     const std::string& extra_header = {})
{
    HttpResult result;
    CURL* curl = curl_easy_init();
    if (curl == nullptr) {
        return result;
    }
    const std::string url = base_url + path;
    const std::string payload = body.dump();
    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, "Content-Type: application/json");
    headers = curl_slist_append(headers, "Expect:");  // 小包不插 100-continue
    if (!extra_header.empty()) {
        headers = curl_slist_append(headers, extra_header.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, payload.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                     static_cast<long>(payload.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_body);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &result.body);
    const CURLcode rc = curl_easy_perform(curl);
    if (rc == CURLE_OK) {
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &result.status);
    }
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    return result;
}

std::string strip_trailing_slash(std::string url)
{
    while (!url.empty() && url.back() == '/') {
        url.pop_back();
    }
    return url;
}

} // namespace

DeviceLookup make_http_device_lookup(std::string base_url,
                                     std::string service_token,
                                     long timeout_ms)
{
    base_url = strip_trailing_slash(std::move(base_url));
    return [base_url, service_token = std::move(service_token), timeout_ms](
               const std::string& fingerprint) -> DeviceLookupVerdict {
        if (fingerprint.empty() || service_token.empty()) {
            return DeviceLookupVerdict::kInconclusive;
        }
        const HttpResult r =
            post_json(base_url, "/api/v1/devices/lookup",
                      json{{"fingerprint", fingerprint}}, timeout_ms,
                      "X-Falcon-Service-Token: " + service_token);
        if (r.status == 200) {
            return DeviceLookupVerdict::kBound;
        }
        if (r.status == 404) {
            return DeviceLookupVerdict::kUnregistered;
        }
        // 403 = 「令牌错」∪「有记录但未在服务」，无法区分——token/部署
        // 配置错不该被负缓存成 30s 失权；400/429/5xx 同理：均按无结论
        // 处理，下次照常询问
        return DeviceLookupVerdict::kInconclusive;
    };
}

} // namespace falcon::accountd
