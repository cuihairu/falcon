/**
 * @file media_quota_manager.hpp
 * @brief MED-014 media cache quota, offline pinning and LRU eviction
 *
 * Manages byte quota across cache allocations, protects offline-pinned
 * allocations from eviction, and returns an explicit structured
 * `InsufficientSpace` decision (with required/available/pinned counts and zero
 * side effects) when no unpinned LRU eviction can satisfy a reservation.
 */
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace falcon {

enum class MediaQuotaDecision : std::uint8_t {
    Ok,
    InsufficientSpace,
    InvalidRequest,
    PinnedLimitExceeded,
};

struct MediaQuotaReservation {
    bool granted = false;
    MediaQuotaDecision decision = MediaQuotaDecision::InvalidRequest;
    std::uint64_t required_bytes = 0;
    std::uint64_t available_bytes = 0;
    std::uint64_t pinned_bytes = 0;
    std::uint64_t used_bytes = 0;
    std::vector<std::string> evicted_owners;
};

struct MediaCacheAllocation {
    std::string owner_id;
    std::uint64_t bytes = 0;
    bool pinned = false;
    std::uint64_t touch_seq = 0;
};

class MediaQuotaManager {
public:
    explicit MediaQuotaManager(std::uint64_t max_bytes);

    bool set_capacity(std::uint64_t max_bytes, std::string& error);
    MediaQuotaReservation reserve(const std::string& owner_id,
                                  std::uint64_t bytes,
                                  bool pin_offline = false);
    bool release(const std::string& owner_id);
    bool pin(const std::string& owner_id);
    bool unpin(const std::string& owner_id);
    bool touch(const std::string& owner_id);

    /// Evict least-recently-touched unpinned owners until used <= target.
    std::vector<std::string> evict_lru(std::uint64_t target_used_bytes);

    [[nodiscard]] std::uint64_t capacity_bytes() const noexcept {
        return capacity_;
    }
    [[nodiscard]] std::uint64_t used_bytes() const noexcept {
        return used_;
    }
    [[nodiscard]] std::uint64_t pinned_bytes() const noexcept {
        return pinned_;
    }
    [[nodiscard]] std::size_t allocation_count() const noexcept {
        return allocations_.size();
    }
    [[nodiscard]] bool contains(const std::string& owner_id) const;

private:
    std::vector<std::string> select_lru_evictions(
        std::uint64_t target_used) const;
    void update_touch(MediaCacheAllocation& allocation);

    std::uint64_t capacity_ = 0;
    std::uint64_t used_ = 0;
    std::uint64_t pinned_ = 0;
    std::uint64_t next_touch_seq_ = 0;
    std::map<std::string, MediaCacheAllocation> allocations_;
};

const char* media_quota_decision_name(MediaQuotaDecision decision) noexcept;

} // namespace falcon
