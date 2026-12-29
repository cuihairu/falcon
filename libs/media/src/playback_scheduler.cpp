#include <falcon/media/playback_scheduler.hpp>

#include <algorithm>

namespace falcon::media {

PlaybackDeadlineScheduler::PlaybackDeadlineScheduler(PlaybackBudget budget,
                                                     DeadlineMs session_start_ms)
    : budget_(budget), session_start_ms_(session_start_ms) {}

ScheduleDecision PlaybackDeadlineScheduler::decide(const ContentManifest& manifest,
                                                   const PlaybackTick& tick) const {
    ScheduleDecision decision;
    if (!validate_content_manifest(manifest, tick.now_ms).ok() ||
        budget_.deadline_ms == 0) {
        return decision;
    }

    const std::uint64_t target_offset = tick.has_request_offset
        ? tick.request_offset : tick.cursor_offset;
    const int index = find_chunk_for_offset(manifest, target_offset);
    if (index < 0) return decision;
    decision.chunk_index = manifest.chunks[static_cast<std::size_t>(index)].index;

    const std::uint64_t request_offset = tick.has_request_offset
        ? tick.request_offset : tick.cursor_offset;
    const auto priority = priority_for_offset(
        manifest, request_offset, tick.cursor_offset, budget_.lookahead_bytes);
    const std::uint64_t slack = tick.available_ahead_bytes > 0
        ? (tick.available_ahead_bytes * budget_.deadline_ms) /
          std::max<std::uint64_t>(1, budget_.lookahead_bytes)
        : 0;
    decision.deadline_at_risk = slack < tick.frame_deadline_ms ||
                                tick.background_bytes_per_tick > budget_.lookahead_bytes;
    decision.budget_ms = decision.deadline_at_risk
        ? budget_.deadline_ms
        : std::max<DeadlineMs>(1, budget_.deadline_ms / 2);

    if (priority == PlaybackPriority::CurrentHole) {
        decision.action = ScheduleAction::FetchCurrentHole;
    } else if (priority == PlaybackPriority::Lookahead) {
        decision.action = decision.deadline_at_risk ? ScheduleAction::FetchLookahead
                                                    : ScheduleAction::DeferToBackground;
    } else {
        decision.action = decision.deadline_at_risk ? ScheduleAction::None
                                                    : ScheduleAction::Prefetch;
    }
    return decision;
}

void PlaybackDeadlineScheduler::record_stall_start(DeadlineMs now_ms) {
    std::lock_guard<std::mutex> lock(mu_);
    if (in_stall_) return;
    in_stall_ = true;
    stall_start_ms_ = now_ms;
    ++telemetry_.stall_count;
}

void PlaybackDeadlineScheduler::record_frame_arrival(DeadlineMs now_ms, bool stalled) {
    std::lock_guard<std::mutex> lock(mu_);
    if (!telemetry_.first_frame_recorded) {
        telemetry_.first_frame_recorded = true;
        telemetry_.first_frame_ms = now_ms >= session_start_ms_
            ? now_ms - session_start_ms_ : 0;
    }
    ++telemetry_.frame_count;
    if (stalled) {
        if (!in_stall_) {
            in_stall_ = true;
            stall_start_ms_ = now_ms;
            ++telemetry_.stall_count;
        }
    } else if (in_stall_) {
        const DeadlineMs duration = now_ms >= stall_start_ms_ ? now_ms - stall_start_ms_ : 0;
        telemetry_.total_stall_ms += duration;
        telemetry_.max_stall_ms = std::max(telemetry_.max_stall_ms, duration);
        in_stall_ = false;
    }
}

PlaybackTelemetry PlaybackDeadlineScheduler::telemetry() const {
    std::lock_guard<std::mutex> lock(mu_);
    return telemetry_;
}

} // namespace falcon::media
