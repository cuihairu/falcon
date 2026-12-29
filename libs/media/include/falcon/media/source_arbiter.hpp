/**
 * @file source_arbiter.hpp
 * @brief MED-010 CDN / origin / Swarm node selection with origin fallback
 *
 * Arbitrates among cache, CDN, origin and Swarm node candidates using
 * authorized/available/expiry gates plus EWMA latency and throughput. A slow,
 * timed-out or disconnected non-origin source is demoted so the next request
 * falls back to origin instead of stalling playback.
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

namespace falcon::media {

enum class MediaSourceRole {
    Cache,
    Cdn,
    Origin,
    SwarmNode,
};

struct SourceCandidate {
    std::string id;
    MediaSourceRole role = MediaSourceRole::Origin;
    bool authorized = false;
    bool available = false;
    std::uint64_t expires_at_epoch = 0;
    double base_latency_ms = 0.0;
    double throughput_bps = 0.0;  // 0 = unknown
};

struct SourceOutcome {
    bool success = false;
    bool disconnected = false;
    bool timed_out = false;
    double latency_ms = 0.0;
    std::uint64_t bytes = 0;
};

enum class FallbackReason {
    None,
    SlowSource,
    Disconnect,
    Timeout,
    SourceUnavailable,
};

struct SourceDecision {
    std::string source_id;
    MediaSourceRole role = MediaSourceRole::Origin;
    bool origin_fallback = false;
    FallbackReason fallback_reason = FallbackReason::None;
    std::string reason;

    bool ok() const { return !source_id.empty(); }
};

struct SourceArbiterConfig {
    double slow_threshold_ms = 250.0;
    double ewma_alpha = 0.3;
    std::size_t max_consecutive_failures = 1;
    bool prefer_cdn_over_origin = true;
    bool allow_swarm = true;
};

struct SourceStats {
    double ewma_latency_ms = 0.0;
    double ewma_throughput_bps = 0.0;
    std::size_t success_count = 0;
    std::size_t failure_count = 0;
    std::size_t consecutive_failures = 0;
    bool demoted = false;
    FallbackReason demote_reason = FallbackReason::None;
};

class MediaSourceArbiter {
public:
    explicit MediaSourceArbiter(SourceArbiterConfig config = {});

    void register_candidate(const SourceCandidate& candidate);
    void remove_candidate(const std::string& id);
    void record_outcome(const std::string& id, const SourceOutcome& outcome);

    /// Select a source for `chunk_bytes` at `now_epoch`. `now_ms` is a caller-
    /// supplied monotonic clock value for deterministic testing.
    SourceDecision select(std::uint64_t chunk_bytes,
                          std::uint64_t now_epoch,
                          std::uint64_t now_ms = 0);

    std::size_t candidate_count() const { return candidates_.size(); }
    std::size_t origin_fallback_count() const { return origin_fallback_count_; }
    std::size_t slow_demotion_count() const { return slow_demotion_count_; }
    std::size_t disconnect_demotion_count() const {
        return disconnect_demotion_count_;
    }
    std::size_t timeout_demotion_count() const {
        return timeout_demotion_count_;
    }
    bool has_stats(const std::string& id) const {
        return stats_.find(id) != stats_.end();
    }
    SourceStats stats(const std::string& id) const;

private:
    bool eligible(const SourceCandidate& candidate,
                  std::uint64_t now_epoch) const;
    double score(const SourceCandidate& candidate,
                 std::uint64_t chunk_bytes) const;
    FallbackReason demote_reason_of(const std::string& id) const;

    SourceArbiterConfig config_;
    std::map<std::string, SourceCandidate> candidates_;
    std::map<std::string, SourceStats> stats_;
    std::size_t origin_fallback_count_ = 0;
    std::size_t slow_demotion_count_ = 0;
    std::size_t disconnect_demotion_count_ = 0;
    std::size_t timeout_demotion_count_ = 0;
};

} // namespace falcon::media
