/**
 * @file next_track_prefetch.cpp
 * @brief MED-021 bounded next-track prefetch and stale read release
 */

#include <falcon/media/next_track_prefetch.hpp>

#include <algorithm>
#include <utility>

namespace falcon {

NextTrackPrefetchCoordinator::NextTrackPrefetchCoordinator(
    FetchFn fetch, MediaQuotaManager& quota, std::uint64_t max_prefetch_bytes)
    : fetch_(std::move(fetch)),
      quota_(quota),
      max_prefetch_bytes_(max_prefetch_bytes) {}

std::string NextTrackPrefetchCoordinator::owner_of(const std::string& track_id) {
    return "prefetch:" + track_id;
}

void NextTrackPrefetchCoordinator::record_event_locked(
    const std::string& track_id, const std::string& action,
    const std::string& reason, std::uint64_t bytes) {
    PrefetchEvent event;
    event.sequence = events_.size() + 1;
    event.track_id = track_id;
    event.action = action;
    event.reason = reason;
    event.bytes = bytes;
    event.generation = generation_;
    events_.push_back(std::move(event));
}

void NextTrackPrefetchCoordinator::release_stale_locked(
    const std::string& keep_track, const char* reason) {
    for (auto it = prefetched_.begin(); it != prefetched_.end();) {
        if (it->first == keep_track) {
            ++it;
            continue;
        }
        const std::string id = it->first;
        const std::uint64_t bytes = static_cast<std::uint64_t>(it->second.bytes.size());
        quota_.release(owner_of(id));
        it = prefetched_.erase(it);
        ++stale_releases_;
        record_event_locked(id, "release_stale", reason, bytes);
    }
    if (!in_flight_owner_.empty() && in_flight_owner_ != owner_of(keep_track)) {
        if (quota_.release(in_flight_owner_)) {
            ++stale_releases_;
            record_event_locked(in_flight_owner_.substr(9), "release_stale",
                                reason, 0);
        }
    }
}

bool NextTrackPrefetchCoordinator::set_queue(
    const std::vector<PrefetchTrack>& tracks, std::string& error) {
    if (tracks.empty()) {
        error = "empty_queue";
        return false;
    }
    std::vector<std::string> ids;
    for (const auto& track : tracks) {
        if (track.track_id.empty() || track.content_id.empty() ||
            track.bytes == 0) {
            error = "invalid_prefetch_track";
            return false;
        }
        if (std::find(ids.begin(), ids.end(), track.track_id) != ids.end()) {
            error = "duplicate_track_id";
            return false;
        }
        ids.push_back(track.track_id);
    }
    std::lock_guard<std::mutex> lock(mutex_);
    ++generation_;
    release_stale_locked(tracks.front().track_id, "queue_replaced");
    queue_ = tracks;
    active_index_ = 0;
    active_track_id_ = tracks.front().track_id;
    in_flight_ = false;
    in_flight_owner_.clear();
    error.clear();
    return true;
}

bool NextTrackPrefetchCoordinator::select_current(const std::string& track_id,
                                                  std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = std::find_if(
        queue_.begin(), queue_.end(),
        [&](const PrefetchTrack& t) { return t.track_id == track_id; });
    if (it == queue_.end()) {
        error = "unknown_track";
        return false;
    }
    if (track_id != active_track_id_) {
        ++generation_;
        release_stale_locked(track_id, "track_switched");
        active_index_ = static_cast<std::size_t>(std::distance(queue_.begin(), it));
        active_track_id_ = track_id;
    }
    error.clear();
    return true;
}

PrefetchResult NextTrackPrefetchCoordinator::prefetch_next() {
    PrefetchResult result;
    PrefetchTrack target;
    std::uint64_t generation = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (in_flight_) {
            result.reason_code = "prefetch_in_flight";
            return result;
        }
        if (active_index_ + 1 >= queue_.size()) {
            result.reason_code = "no_next_track";
            return result;
        }
        target = queue_[active_index_ + 1];
        if (prefetched_.count(target.track_id)) {
            result.allowed = true;
            result.reason_code = "already_prefetched";
            result.track_id = target.track_id;
            return result;
        }
        if (target.bytes > max_prefetch_bytes_) {
            result.reason_code = "prefetch_budget_exceeded";
            result.track_id = target.track_id;
            record_event_locked(target.track_id, "prefetch_denied",
                                result.reason_code, target.bytes);
            return result;
        }
        const auto reservation = quota_.reserve(owner_of(target.track_id),
                                                target.bytes);
        if (!reservation.granted) {
            result.reason_code = reservation.decision ==
                                         MediaQuotaDecision::InsufficientSpace
                                     ? "insufficient_space"
                                     : "quota_reservation_failed";
            result.track_id = target.track_id;
            record_event_locked(target.track_id, "prefetch_denied",
                                result.reason_code, target.bytes);
            return result;
        }
        in_flight_ = true;
        in_flight_owner_ = owner_of(target.track_id);
        generation = generation_;
    }

    const PrefetchOutcome outcome = fetch_ ? fetch_(target)
                                           : PrefetchOutcome{false, target.track_id,
                                                             {}, "no_fetch_handler"};
    {
        std::lock_guard<std::mutex> lock(mutex_);
        in_flight_ = false;
        in_flight_owner_.clear();
        if (generation != generation_ || active_track_id_ == target.track_id) {
            // The active track changed (or became the prefetched track) while
            // the upstream read was running: release quota and drop bytes.
            quota_.release(owner_of(target.track_id));
            ++discarded_fetches_;
            result.reason_code = "stale_fetch_discarded";
            result.track_id = target.track_id;
            record_event_locked(target.track_id, "discard_stale",
                                result.reason_code, outcome.bytes.size());
            return result;
        }
        if (!outcome.success || outcome.bytes.size() != target.bytes) {
            quota_.release(owner_of(target.track_id));
            result.reason_code = outcome.success ? "prefetch_size_mismatch"
                                                 : outcome.error.empty()
                                                       ? "prefetch_failed"
                                                       : outcome.error;
            result.track_id = target.track_id;
            record_event_locked(target.track_id, "prefetch_failed",
                                result.reason_code, outcome.bytes.size());
            return result;
        }
        prefetched_[target.track_id] = Prefetched{outcome.bytes, generation};
        result.allowed = true;
        result.reason_code = "ok";
        result.track_id = target.track_id;
        result.reserved_bytes = target.bytes;
        record_event_locked(target.track_id, "prefetched", "ok", target.bytes);
        return result;
    }
}

bool NextTrackPrefetchCoordinator::take_prefetched(
    const std::string& track_id, std::vector<std::uint8_t>& out,
    std::string& error) {
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = prefetched_.find(track_id);
    if (it == prefetched_.end()) {
        error = "no_prefetched_data";
        return false;
    }
    // Quota ownership transfers to the caller consuming the prefetched bytes.
    out = std::move(it->second.bytes);
    prefetched_.erase(it);
    record_event_locked(track_id, "consumed", "ok", out.size());
    error.clear();
    return true;
}

std::string NextTrackPrefetchCoordinator::active_track() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return active_track_id_;
}

std::string NextTrackPrefetchCoordinator::next_track_id() const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (active_index_ + 1 >= queue_.size()) return {};
    return queue_[active_index_ + 1].track_id;
}

bool NextTrackPrefetchCoordinator::has_prefetched(
    const std::string& track_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return prefetched_.count(track_id) != 0;
}

std::vector<PrefetchEvent> NextTrackPrefetchCoordinator::events() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return events_;
}

} // namespace falcon
