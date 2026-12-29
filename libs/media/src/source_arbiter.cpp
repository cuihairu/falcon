/**
 * @file source_arbiter.cpp
 * @brief MED-010 CDN / origin / Swarm node arbitration and origin fallback
 */

#include <falcon/media/source_arbiter.hpp>

#include <algorithm>
#include <limits>

namespace falcon::media {

namespace {

std::string role_name(MediaSourceRole role) {
    switch (role) {
        case MediaSourceRole::Cache: return "cache";
        case MediaSourceRole::Cdn: return "cdn";
        case MediaSourceRole::Origin: return "origin";
        case MediaSourceRole::SwarmNode: return "swarm_node";
    }
    return "unknown";
}

} // namespace

MediaSourceArbiter::MediaSourceArbiter(SourceArbiterConfig config)
    : config_(config) {}

void MediaSourceArbiter::register_candidate(
    const SourceCandidate& candidate) {
    candidates_[candidate.id] = candidate;
    if (stats_.find(candidate.id) == stats_.end()) {
        SourceStats s;
        s.ewma_latency_ms = candidate.base_latency_ms;
        s.ewma_throughput_bps = candidate.throughput_bps;
        stats_[candidate.id] = s;
    }
}

void MediaSourceArbiter::remove_candidate(const std::string& id) {
    candidates_.erase(id);
    stats_.erase(id);
}

bool MediaSourceArbiter::eligible(const SourceCandidate& candidate,
                                  std::uint64_t now_epoch) const {
    if (!candidate.authorized || !candidate.available) {
        return false;
    }
    if (candidate.expires_at_epoch != 0 &&
        now_epoch >= candidate.expires_at_epoch) {
        return false;
    }
    if (candidate.role == MediaSourceRole::SwarmNode && !config_.allow_swarm) {
        return false;
    }
    const auto it = stats_.find(candidate.id);
    if (it != stats_.end() && it->second.demoted) {
        return false;
    }
    return true;
}

double MediaSourceArbiter::score(const SourceCandidate& candidate,
                                 std::uint64_t chunk_bytes) const {
    const auto it = stats_.find(candidate.id);
    const double latency =
        (it != stats_.end()) ? it->second.ewma_latency_ms
                             : candidate.base_latency_ms;
    const double throughput =
        (it != stats_.end()) ? it->second.ewma_throughput_bps
                             : candidate.throughput_bps;
    double transfer_ms = 0.0;
    if (throughput > 0.0 && chunk_bytes > 0) {
        transfer_ms = static_cast<double>(chunk_bytes) * 8.0 / throughput *
                      1000.0;
    }
    double penalty = 0.0;
    if (candidate.role == MediaSourceRole::Cache) {
        penalty = -1000000.0;  // local verified cache always wins
    } else if (candidate.role == MediaSourceRole::Cdn &&
               config_.prefer_cdn_over_origin) {
        penalty = -50.0;
    } else if (candidate.role == MediaSourceRole::SwarmNode) {
        penalty = 25.0;
    }
    return latency + transfer_ms + penalty;
}

FallbackReason MediaSourceArbiter::demote_reason_of(
    const std::string& id) const {
    const auto it = stats_.find(id);
    return (it != stats_.end()) ? it->second.demote_reason
                                : FallbackReason::None;
}

void MediaSourceArbiter::record_outcome(const std::string& id,
                                        const SourceOutcome& outcome) {
    const auto cit = candidates_.find(id);
    if (cit == candidates_.end()) {
        return;
    }
    auto& s = stats_[id];
    const double alpha = std::clamp(config_.ewma_alpha, 0.01, 1.0);
    const double previous_latency =
        (s.success_count + s.failure_count == 0)
            ? cit->second.base_latency_ms
            : s.ewma_latency_ms;
    s.ewma_latency_ms =
        alpha * outcome.latency_ms + (1.0 - alpha) * previous_latency;
    if (outcome.success && outcome.bytes > 0 && outcome.latency_ms > 0.0) {
        const double measured_bps =
            static_cast<double>(outcome.bytes) * 8.0 / outcome.latency_ms *
            1000.0;
        s.ewma_throughput_bps =
            (s.ewma_throughput_bps > 0.0)
                ? alpha * measured_bps + (1.0 - alpha) * s.ewma_throughput_bps
                : measured_bps;
    }

    if (!outcome.success || outcome.timed_out || outcome.disconnected) {
        ++s.failure_count;
        ++s.consecutive_failures;
    } else {
        ++s.success_count;
        s.consecutive_failures = 0;
    }

    if (cit->second.role == MediaSourceRole::Origin) {
        return;  // origin never demotes: it is the fallback target
    }

    const bool slow =
        outcome.success && outcome.latency_ms > config_.slow_threshold_ms;
    const bool fatal =
        outcome.disconnected || outcome.timed_out ||
        s.consecutive_failures >= config_.max_consecutive_failures;
    if (slow || fatal) {
        s.demoted = true;
        if (outcome.disconnected) {
            s.demote_reason = FallbackReason::Disconnect;
            ++disconnect_demotion_count_;
        } else if (outcome.timed_out) {
            s.demote_reason = FallbackReason::Timeout;
            ++timeout_demotion_count_;
        } else if (slow) {
            s.demote_reason = FallbackReason::SlowSource;
            ++slow_demotion_count_;
        } else {
            s.demote_reason = FallbackReason::SourceUnavailable;
        }
    } else if (outcome.success) {
        s.demoted = false;
        s.demote_reason = FallbackReason::None;
    }
}

SourceDecision MediaSourceArbiter::select(std::uint64_t chunk_bytes,
                                          std::uint64_t now_epoch,
                                          std::uint64_t /*now_ms*/) {
    SourceDecision decision;
    std::string best_id;
    double best_score = std::numeric_limits<double>::infinity();
    bool saw_demoted_non_origin = false;
    FallbackReason aggregate_reason = FallbackReason::None;
    bool has_origin = false;
    bool origin_eligible = false;

    for (const auto& entry : candidates_) {
        const auto& candidate = entry.second;
        const auto sit = stats_.find(entry.first);
        const bool demoted = (sit != stats_.end() && sit->second.demoted);
        if (candidate.role == MediaSourceRole::Origin) {
            has_origin = true;
            if (!demoted && eligible(candidate, now_epoch)) {
                origin_eligible = true;
            }
            continue;
        }
        if (demoted && candidate.role != MediaSourceRole::Cache) {
            saw_demoted_non_origin = true;
            const auto reason = demote_reason_of(entry.first);
            if (reason == FallbackReason::Disconnect ||
                reason == FallbackReason::Timeout ||
                reason == FallbackReason::SlowSource) {
                aggregate_reason = reason;
            } else if (aggregate_reason == FallbackReason::None) {
                aggregate_reason = reason;
            }
            continue;
        }
        if (!eligible(candidate, now_epoch)) {
            continue;
        }
        const double s = score(candidate, chunk_bytes);
        if (best_id.empty() || s < best_score ||
            (s == best_score && entry.first < best_id)) {
            best_score = s;
            best_id = entry.first;
        }
    }

    if (!best_id.empty()) {
        const auto& chosen = candidates_.at(best_id);
        decision.source_id = best_id;
        decision.role = chosen.role;
        decision.reason = "selected " + role_name(chosen.role);
        return decision;
    }

    if (has_origin && origin_eligible) {
        for (const auto& entry : candidates_) {
            if (entry.second.role == MediaSourceRole::Origin &&
                eligible(entry.second, now_epoch)) {
                decision.source_id = entry.first;
                decision.role = MediaSourceRole::Origin;
                decision.origin_fallback = true;
                decision.fallback_reason = saw_demoted_non_origin
                                               ? aggregate_reason
                                               : FallbackReason::SourceUnavailable;
                decision.reason = std::string("origin fallback: ") +
                                  (saw_demoted_non_origin
                                       ? "non-origin source demoted"
                                       : "no faster eligible source");
                ++origin_fallback_count_;
                return decision;
            }
        }
    }

    decision.reason = "no eligible source";
    return decision;
}

SourceStats MediaSourceArbiter::stats(const std::string& id) const {
    const auto it = stats_.find(id);
    return (it != stats_.end()) ? it->second : SourceStats{};
}

} // namespace falcon::media
