/**
 * @file http_range_session.cpp
 * @brief MED-012 libcurl HEAD / Range session implementation
 */

#include <falcon/media/http_range_session.hpp>

#include <curl/curl.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstring>
#include <sstream>
#include <string>

namespace falcon::media {

namespace {

std::size_t append_bytes(char* ptr, std::size_t size, std::size_t nmemb,
                         void* userdata) {
    const std::size_t count = size * nmemb;
    static_cast<std::string*>(userdata)->append(ptr, count);
    return count;
}

std::size_t capture_header(char* buffer, std::size_t size, std::size_t nmemb,
                           void* userdata) {
    const std::size_t count = size * nmemb;
    static_cast<std::string*>(userdata)->append(buffer, count);
    return count;
}

std::string lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string trim(std::string s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return s.substr(first, last - first + 1);
}

std::string header_value(const std::string& headers,
                         const std::string& name) {
    const std::string target = lower_copy(name) + ":";
    std::istringstream stream(headers);
    std::string line;
    while (std::getline(stream, line)) {
        const std::string lower = lower_copy(line);
        if (lower.compare(0, target.size(), target) == 0) {
            return trim(line.substr(target.size()));
        }
    }
    return {};
}

bool parse_u64(const std::string& text, std::uint64_t& out) {
    if (text.empty()) return false;
    std::uint64_t value = 0;
    for (char c : text) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10) return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

bool parse_content_range(const std::string& value, std::uint64_t& start,
                         std::uint64_t& end, std::uint64_t& total,
                         bool& unsatisfied) {
    unsatisfied = false;
    std::string body = trim(value);
    const auto slash = body.find('/');
    if (slash == std::string::npos) return false;
    const std::string range_part = trim(body.substr(0, slash));
    const std::string total_part = trim(body.substr(slash + 1));
    if (total_part == "*" || range_part == "bytes *") {
        // RFC 9110 unsatisfied-range form: "bytes */<complete-length>".
        if (total_part != "*") {
            if (!parse_u64(total_part, total)) return false;
        }
        unsatisfied = true;
        return true;
    }
    if (!parse_u64(total_part, total)) return false;
    if (range_part.compare(0, 5, "bytes") != 0) return false;
    const std::string span = trim(range_part.substr(5));
    const auto dash = span.find('-');
    if (dash == std::string::npos) return false;
    return parse_u64(span.substr(0, dash), start) &&
           parse_u64(span.substr(dash + 1), end);
}

std::string normalize_etag(std::string value) {
    value = trim(std::move(value));
    if (value.compare(0, 2, "W/") == 0) {
        value = trim(value.substr(2));
    }
    if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
        return value.substr(1, value.size() - 2);
    }
    return value;
}

bool is_session_expired(long status) {
    return status == 401 || status == 403;
}

struct CurlHandle {
    CURL* ptr = nullptr;
    ~CurlHandle() {
        if (ptr != nullptr) curl_easy_cleanup(ptr);
    }
};

struct HeaderList {
    curl_slist* ptr = nullptr;
    ~HeaderList() {
        if (ptr != nullptr) curl_slist_free_all(ptr);
    }
};

} // namespace

MediaHttpRangeSession::MediaHttpRangeSession(MediaHttpSessionConfig config)
    : config_(std::move(config)) {}

void MediaHttpRangeSession::set_session_id(std::string session_id) {
    config_.session_id = std::move(session_id);
}

MediaHeadInfo MediaHttpRangeSession::head() {
    MediaHeadInfo info;
    if (config_.base_url.empty() || config_.asset_path.empty()) {
        info.reason = "missing URL";
        return info;
    }
    CurlHandle curl{curl_easy_init()};
    HeaderList headers;
    if (curl.ptr == nullptr) {
        info.reason = "curl init failed";
        return info;
    }
    std::string response_headers;
    const std::string url = config_.base_url + config_.asset_path;
    headers.ptr = curl_slist_append(headers.ptr, "Accept: */*");
    if (!config_.session_id.empty()) {
        headers.ptr = curl_slist_append(
            headers.ptr, ("X-Falcon-Session: " + config_.session_id).c_str());
    }
    curl_easy_setopt(curl.ptr, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.ptr, CURLOPT_HTTPHEADER, headers.ptr);
    curl_easy_setopt(curl.ptr, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(curl.ptr, CURLOPT_HEADERFUNCTION, capture_header);
    curl_easy_setopt(curl.ptr, CURLOPT_HEADERDATA, &response_headers);
    curl_easy_setopt(curl.ptr, CURLOPT_TIMEOUT_MS, config_.timeout_ms);
    curl_easy_setopt(curl.ptr, CURLOPT_NOSIGNAL, 1L);

    if (curl_easy_perform(curl.ptr) != CURLE_OK) {
        info.reason = "HEAD transport failed";
        return info;
    }
    long status = 0;
    curl_easy_getinfo(curl.ptr, CURLINFO_RESPONSE_CODE, &status);
    info.status_code = status;
    if (is_session_expired(status)) {
        ++expired_session_count_;
        info.reason = "session expired";
        return info;
    }
    if (status < 200 || status >= 300) {
        info.reason = "HEAD rejected";
        return info;
    }
    const std::string length = header_value(response_headers, "Content-Length");
    if (!parse_u64(length, info.total_size)) {
        info.reason = "missing Content-Length";
        return info;
    }
    const std::string accept_ranges =
        lower_copy(header_value(response_headers, "Accept-Ranges"));
    info.accept_ranges = accept_ranges.find("bytes") != std::string::npos;
    info.etag = normalize_etag(header_value(response_headers, "ETag"));
    info.success = true;
    return info;
}

MediaRangeResult MediaHttpRangeSession::get_range(
    const MediaRangeRequest& request) {
    MediaRangeResult result;
    if (config_.base_url.empty() || config_.asset_path.empty() ||
        request.length == 0) {
        result.reason = "invalid request";
        result.status = MediaHttpStatus::InvalidResponse;
        return result;
    }
    if (request.offset > UINT64_MAX - (request.length - 1)) {
        result.reason = "range overflow";
        result.status = MediaHttpStatus::InvalidResponse;
        return result;
    }
    const std::uint64_t end = request.offset + request.length - 1;

    CurlHandle curl{curl_easy_init()};
    HeaderList headers;
    if (curl.ptr == nullptr) {
        result.reason = "curl init failed";
        return result;
    }
    std::string response_headers;
    std::string response_body;
    const std::string url = config_.base_url + config_.asset_path;
    headers.ptr = curl_slist_append(headers.ptr, "Accept: */*");
    if (!config_.session_id.empty()) {
        headers.ptr = curl_slist_append(
            headers.ptr, ("X-Falcon-Session: " + config_.session_id).c_str());
    }
    // libcurl's CURLOPT_RANGE expects the raw byte-spec ("start-end") and
    // emits the "bytes=" unit prefix itself.
    const std::string range_value =
        std::to_string(request.offset) + "-" + std::to_string(end);
    curl_easy_setopt(curl.ptr, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl.ptr, CURLOPT_HTTPHEADER, headers.ptr);
    curl_easy_setopt(curl.ptr, CURLOPT_RANGE, range_value.c_str());
    curl_easy_setopt(curl.ptr, CURLOPT_HEADERFUNCTION, capture_header);
    curl_easy_setopt(curl.ptr, CURLOPT_HEADERDATA, &response_headers);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEFUNCTION, append_bytes);
    curl_easy_setopt(curl.ptr, CURLOPT_WRITEDATA, &response_body);
    curl_easy_setopt(curl.ptr, CURLOPT_TIMEOUT_MS, config_.timeout_ms);
    curl_easy_setopt(curl.ptr, CURLOPT_NOSIGNAL, 1L);

    if (curl_easy_perform(curl.ptr) != CURLE_OK) {
        result.reason = "GET transport failed";
        result.status = MediaHttpStatus::TransportError;
        return result;
    }
    long status = 0;
    curl_easy_getinfo(curl.ptr, CURLINFO_RESPONSE_CODE, &status);
    result.status_code = status;
    if (is_session_expired(status)) {
        ++expired_session_count_;
        result.status = MediaHttpStatus::SessionExpired;
        result.reason = "session expired";
        return result;
    }
    if (status == 416) {
        result.status = MediaHttpStatus::RangeNotSatisfiable416;
        std::uint64_t s = 0, e = 0, total = 0;
        bool unsatisfied = false;
        if (parse_content_range(header_value(response_headers,
                                              "Content-Range"),
                                s, e, total, unsatisfied) &&
            unsatisfied) {
            result.total_size = total;
        }
        result.reason = "range not satisfiable";
        return result;
    }
    if (status == 200) {
        // A 200 means the server ignored Range and sent the whole entity from
        // byte 0, so the returned bytes start at offset 0, not request.offset.
        result.status = MediaHttpStatus::Ok200;
        result.offset = 0;
        result.total_size = response_body.size();
        result.bytes.assign(response_body.begin(), response_body.end());
        return result;
    }
    if (status != 206) {
        result.status = MediaHttpStatus::InvalidResponse;
        result.reason = "unexpected status";
        return result;
    }
    std::uint64_t s = 0, e = 0, total = 0;
    bool unsatisfied = false;
    if (!parse_content_range(header_value(response_headers, "Content-Range"),
                             s, e, total, unsatisfied) ||
        unsatisfied || s != request.offset || e != end ||
        response_body.size() != (e - s + 1)) {
        result.status = MediaHttpStatus::InvalidResponse;
        result.reason = "Content-Range mismatch";
        result.bytes.clear();
        return result;
    }
    result.status = MediaHttpStatus::Partial206;
    result.offset = s;
    result.total_size = total;
    result.bytes.assign(response_body.begin(), response_body.end());
    return result;
}

} // namespace falcon::media
