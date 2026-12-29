/**
 * @file playback_telemetry.cpp
 * @brief MED-015 credential-free playback and cache telemetry
 */

#include <falcon/media/playback_telemetry.hpp>

#include <algorithm>
#include <cctype>
#include <sstream>

namespace falcon {

namespace {

std::string lowercase(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) {
                       return static_cast<char>(std::tolower(c));
                   });
    return value;
}

} // namespace

double MediaPlaybackMetrics::cache_hit_ratio() const noexcept {
    const std::uint64_t total = cache_hit_bytes + cache_miss_bytes;
    return (total == 0) ? 0.0
                        : (static_cast<double>(cache_hit_bytes) /
                           static_cast<double>(total));
}

bool contains_media_credential_like_text(const std::string& text) {
    const std::string lower = lowercase(text);
    for (const char* needle : {
             "token", "password", "passwd", "secret", "authorization",
             "cookie", "bearer", "apikey", "api_key", "http://", "https://",
             "userinfo@", "private_key"}) {
        if (lower.find(needle) != std::string::npos) return true;
    }
    return false;
}

void MediaPlaybackTelemetry::record_first_frame(std::uint64_t elapsed_ms) {
    metrics_.first_frame_recorded = true;
    metrics_.first_frame_ms = elapsed_ms;
}

void MediaPlaybackTelemetry::record_rebuffer(std::uint64_t duration_ms) {
    ++metrics_.rebuffer_count;
    metrics_.rebuffer_total_ms += duration_ms;
    if (duration_ms > metrics_.rebuffer_max_ms) {
        metrics_.rebuffer_max_ms = duration_ms;
    }
}

void MediaPlaybackTelemetry::record_seek(std::uint64_t duration_ms) {
    ++metrics_.seek_count;
    metrics_.seek_total_ms += duration_ms;
    if (duration_ms > metrics_.seek_max_ms) {
        metrics_.seek_max_ms = duration_ms;
    }
}

void MediaPlaybackTelemetry::record_chunk_served(ChunkSourceKind kind,
                                                 std::uint64_t bytes,
                                                 bool origin_fallback) {
    ++metrics_.chunk_events;
    switch (kind) {
        case ChunkSourceKind::Cache:
            metrics_.cache_hit_bytes += bytes;
            break;
        case ChunkSourceKind::Origin:
            metrics_.cache_miss_bytes += bytes;
            metrics_.origin_bytes += bytes;
            break;
        case ChunkSourceKind::Swarm:
            metrics_.cache_miss_bytes += bytes;
            metrics_.swarm_bytes += bytes;
            break;
        case ChunkSourceKind::Unavailable:
            break;
    }
    if (origin_fallback) ++metrics_.origin_fallback_count;
}

void MediaPlaybackTelemetry::reset() {
    metrics_ = MediaPlaybackMetrics{};
}

std::string MediaPlaybackTelemetry::export_json() const {
    std::ostringstream out;
    out << "{\"first_frame_recorded\":"
        << (metrics_.first_frame_recorded ? "true" : "false")
        << ",\"first_frame_ms\":" << metrics_.first_frame_ms
        << ",\"rebuffer_count\":" << metrics_.rebuffer_count
        << ",\"rebuffer_total_ms\":" << metrics_.rebuffer_total_ms
        << ",\"rebuffer_max_ms\":" << metrics_.rebuffer_max_ms
        << ",\"seek_count\":" << metrics_.seek_count
        << ",\"seek_total_ms\":" << metrics_.seek_total_ms
        << ",\"seek_max_ms\":" << metrics_.seek_max_ms
        << ",\"cache_hit_bytes\":" << metrics_.cache_hit_bytes
        << ",\"cache_miss_bytes\":" << metrics_.cache_miss_bytes
        << ",\"origin_bytes\":" << metrics_.origin_bytes
        << ",\"swarm_bytes\":" << metrics_.swarm_bytes
        << ",\"origin_fallback_count\":" << metrics_.origin_fallback_count
        << ",\"chunk_events\":" << metrics_.chunk_events
        << ",\"cache_hit_ratio\":" << metrics_.cache_hit_ratio() << "}";
    const std::string json = out.str();
    if (contains_media_credential_like_text(json)) return {};
    return json;
}

} // namespace falcon
