/**
 * @file playback_telemetry.hpp
 * @brief MED-015 credential-free playback and cache telemetry
 *
 * Records first-frame latency, rebuffering, seek duration, origin fallback
 * volume and cache hits/misses using only numeric metrics and a constrained
 * ChunkSourceKind enum. No URLs, headers, tokens or free-form strings enter the
 * telemetry; JSON export fails closed if credential-like text is detected.
 */
#pragma once

#include <cstdint>
#include <string>

#include <falcon/media/playback_policy.hpp>

namespace falcon {

using ChunkSourceKind = media::ChunkSourceKind;

struct MediaPlaybackMetrics {
    bool first_frame_recorded = false;
    std::uint64_t first_frame_ms = 0;
    std::uint64_t rebuffer_count = 0;
    std::uint64_t rebuffer_total_ms = 0;
    std::uint64_t rebuffer_max_ms = 0;
    std::uint64_t seek_count = 0;
    std::uint64_t seek_total_ms = 0;
    std::uint64_t seek_max_ms = 0;
    std::uint64_t cache_hit_bytes = 0;
    std::uint64_t cache_miss_bytes = 0;
    std::uint64_t origin_bytes = 0;
    std::uint64_t swarm_bytes = 0;
    std::uint64_t origin_fallback_count = 0;
    std::uint64_t chunk_events = 0;

    [[nodiscard]] double cache_hit_ratio() const noexcept;
};

/// Detect credential-like text (auth headers, tokens, secrets, URLs).
[[nodiscard]] bool contains_media_credential_like_text(
    const std::string& text);

class MediaPlaybackTelemetry {
public:
    void record_first_frame(std::uint64_t elapsed_ms);
    void record_rebuffer(std::uint64_t duration_ms);
    void record_seek(std::uint64_t duration_ms);
    void record_chunk_served(ChunkSourceKind kind, std::uint64_t bytes,
                             bool origin_fallback = false);
    void reset();

    [[nodiscard]] MediaPlaybackMetrics snapshot() const noexcept {
        return metrics_;
    }
    /// Fixed-schema JSON with numeric fields only; empty on credential alarm.
    [[nodiscard]] std::string export_json() const;

private:
    MediaPlaybackMetrics metrics_;
};

} // namespace falcon
