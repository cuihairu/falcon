/**
 * @file http_range_session.hpp
 * @brief MED-012 HTTP HEAD / Range session client for loopback proxy validation
 *
 * Uses the standalone media transport stack (no daemon). The session token is
 * carried in the X-Falcon-Session header and is not logged or stored in
 * telemetry. Only 200/206 with a matching Content-Range are accepted as data.
 */
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace falcon::media {

struct MediaHttpSessionConfig {
    std::string base_url;      // e.g. http://127.0.0.1:port
    std::string asset_path = "/asset";
    std::string session_id;
    long timeout_ms = 5000;
};

enum class MediaHttpStatus {
    Ok200,
    Partial206,
    RangeNotSatisfiable416,
    SessionExpired,
    TransportError,
    InvalidResponse,
};

struct MediaHeadInfo {
    bool success = false;
    long status_code = 0;
    std::uint64_t total_size = 0;
    bool accept_ranges = false;
    std::string etag;
    std::string reason;

    bool ok() const { return success; }
};

struct MediaRangeRequest {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
};

struct MediaRangeResult {
    MediaHttpStatus status = MediaHttpStatus::TransportError;
    long status_code = 0;
    std::uint64_t offset = 0;
    std::uint64_t total_size = 0;
    std::vector<unsigned char> bytes;
    std::string reason;

    bool ok() const {
        return status == MediaHttpStatus::Ok200 ||
               status == MediaHttpStatus::Partial206;
    }
};

class MediaHttpRangeSession {
public:
    explicit MediaHttpRangeSession(MediaHttpSessionConfig config);

    MediaHeadInfo head();
    MediaRangeResult get_range(const MediaRangeRequest& request);

    void set_session_id(std::string session_id);
    std::string session_id() const { return config_.session_id; }
    int expired_session_count() const { return expired_session_count_; }

private:
    MediaHttpSessionConfig config_;
    int expired_session_count_ = 0;
};

} // namespace falcon::media
