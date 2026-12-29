/**
 * @file next_track_prefetch.hpp
 * @brief MED-021 next-track prefetch with stale-read release on track switch
 *
 * Prefetches only the immediate next track using a bounded byte budget and a
 * MED-014 quota reservation. Switching the active track invalidates the
 * prefetch generation, releases every stale prefetched read/quota allocation
 * and discards any in-flight stale fetch result so old tracks never retain
 * cache capacity after a track change.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <falcon/media/media_quota_manager.hpp>

namespace falcon {

struct PrefetchTrack {
    std::string track_id;
    std::string content_id;
    std::uint64_t content_version = 0;
    std::uint64_t offset = 0;
    std::uint64_t bytes = 0;
};

struct PrefetchOutcome {
    bool success = false;
    std::string track_id;
    std::vector<std::uint8_t> bytes;
    std::string error;
};

struct PrefetchResult {
    bool allowed = false;
    std::string reason_code = "not_evaluated";
    std::string track_id;
    std::uint64_t reserved_bytes = 0;
};

struct PrefetchEvent {
    std::uint64_t sequence = 0;
    std::string track_id;
    std::string action;
    std::string reason;
    std::uint64_t bytes = 0;
    std::uint64_t generation = 0;
};

class NextTrackPrefetchCoordinator {
public:
    using FetchFn = std::function<PrefetchOutcome(const PrefetchTrack&)>;

    NextTrackPrefetchCoordinator(FetchFn fetch,
                                 MediaQuotaManager& quota,
                                 std::uint64_t max_prefetch_bytes);

    bool set_queue(const std::vector<PrefetchTrack>& tracks, std::string& error);
    bool select_current(const std::string& track_id, std::string& error);

    PrefetchResult prefetch_next();
    bool take_prefetched(const std::string& track_id,
                         std::vector<std::uint8_t>& out,
                         std::string& error);

    [[nodiscard]] std::string active_track() const;
    [[nodiscard]] std::string next_track_id() const;
    [[nodiscard]] bool has_prefetched(const std::string& track_id) const;
    [[nodiscard]] std::size_t stale_release_count() const noexcept {
        return stale_releases_;
    }
    [[nodiscard]] std::size_t discarded_fetch_count() const noexcept {
        return discarded_fetches_;
    }
    [[nodiscard]] std::vector<PrefetchEvent> events() const;

private:
    static std::string owner_of(const std::string& track_id);
    void release_stale_locked(const std::string& keep_track,
                              const char* reason);
    void record_event_locked(const std::string& track_id,
                             const std::string& action,
                             const std::string& reason,
                             std::uint64_t bytes);

    FetchFn fetch_;
    MediaQuotaManager& quota_;
    std::uint64_t max_prefetch_bytes_;
    mutable std::mutex mutex_;
    std::vector<PrefetchTrack> queue_;
    std::size_t active_index_ = 0;
    std::string active_track_id_;
    std::uint64_t generation_ = 0;
    bool in_flight_ = false;
    std::string in_flight_owner_;
    struct Prefetched {
        std::vector<std::uint8_t> bytes;
        std::uint64_t generation = 0;
    };
    std::map<std::string, Prefetched> prefetched_;
    std::vector<PrefetchEvent> events_;
    std::size_t stale_releases_ = 0;
    std::size_t discarded_fetches_ = 0;
};

} // namespace falcon
