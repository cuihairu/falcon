/**
 * @file media_swarm_curl_transport.cpp
 * @brief MED-008 libcurl transport for the standalone media Swarm client
 */

#include <falcon/media/media_swarm_transport.hpp>

#include <curl/curl.h>

#include <cstddef>
#include <string>

namespace falcon::media {

namespace {

std::size_t append_body(char* ptr, std::size_t size, std::size_t nmemb,
                        void* userdata) {
    const std::size_t bytes = size * nmemb;
    static_cast<std::string*>(userdata)->append(ptr, bytes);
    return bytes;
}

} // namespace

MediaSwarmTransport make_curl_media_swarm_transport(
    const MediaSwarmCurlOptions& options) {
    if (options.base_url.empty() || options.rpc_path.empty() ||
        options.rpc_path.front() != '/' || options.timeout_ms <= 0) {
        return {};
    }
    const std::string url = options.base_url + options.rpc_path;
    const std::string bearer = options.bearer_token;

    return [url, bearer, timeout_ms = options.timeout_ms](
               const std::string& /*method*/,
               const std::string& json_body) -> MediaSwarmReply {
        MediaSwarmReply reply;
        CURL* curl = curl_easy_init();
        if (curl == nullptr) {
            reply.transport_error = "curl_easy_init failed";
            return reply;
        }
        curl_slist* headers = nullptr;
        headers = curl_slist_append(headers, "Content-Type: application/json");
        if (!bearer.empty()) {
            headers = curl_slist_append(
                headers, ("Authorization: Bearer " + bearer).c_str());
        }
        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE,
                         static_cast<long>(json_body.size()));
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_body);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &reply.body);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT_MS, timeout_ms);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

        const CURLcode rc = curl_easy_perform(curl);
        if (rc == CURLE_OK) {
            reply.transport_ok = true;
            curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &reply.http_status);
        } else {
            reply.transport_error = curl_easy_strerror(rc);
        }
        curl_slist_free_all(headers);
        curl_easy_cleanup(curl);
        return reply;
    };
}

} // namespace falcon::media
