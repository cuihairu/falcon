/**
 * @file media_quota_manager.cpp
 * @brief MED-014 media cache quota, offline pinning and LRU eviction
 */

#include <falcon/media/media_quota_manager.hpp>

#include <algorithm>
#include <utility>

namespace falcon {

const char* media_quota_decision_name(MediaQuotaDecision decision) noexcept {
    switch (decision) {
        case MediaQuotaDecision::Ok: return "ok";
        case MediaQuotaDecision::InsufficientSpace: return "insufficient_space";
        case MediaQuotaDecision::InvalidRequest: return "invalid_request";
        case MediaQuotaDecision::PinnedLimitExceeded: return "pinned_limit_exceeded";
    }
    return "unknown";
}

MediaQuotaManager::MediaQuotaManager(std::uint64_t max_bytes)
    : capacity_(max_bytes) {}

void MediaQuotaManager::update_touch(MediaCacheAllocation& allocation) {
    allocation.touch_seq = ++next_touch_seq_;
}

bool MediaQuotaManager::set_capacity(std::uint64_t max_bytes,
                                     std::string& error) {
    if (max_bytes < pinned_) {
        error = "pinned_limit_exceeded";
        return false;
    }
    capacity_ = max_bytes;
    auto evicted = select_lru_evictions(capacity_);
    for (const auto& owner : evicted) {
        used_ -= allocations_.at(owner).bytes;
        allocations_.erase(owner);
    }
    error.clear();
    return true;
}

std::vector<std::string> MediaQuotaManager::select_lru_evictions(
    std::uint64_t target_used) const {
    std::vector<const MediaCacheAllocation*> ordered;
    ordered.reserve(allocations_.size());
    for (const auto& [id, allocation] : allocations_) {
        if (!allocation.pinned) ordered.push_back(&allocation);
    }
    std::sort(ordered.begin(), ordered.end(),
              [](const MediaCacheAllocation* a, const MediaCacheAllocation* b) {
                  if (a->touch_seq != b->touch_seq) {
                      return a->touch_seq < b->touch_seq;
                  }
                  return a->owner_id < b->owner_id;
              });
    std::vector<std::string> evicted;
    std::uint64_t current = used_;
    for (const auto* allocation : ordered) {
        if (current <= target_used) break;
        evicted.push_back(allocation->owner_id);
        current -= allocation->bytes;
    }
    return evicted;
}

std::vector<std::string> MediaQuotaManager::evict_lru(
    std::uint64_t target_used_bytes) {
    const auto evicted = select_lru_evictions(target_used_bytes);
    for (const auto& owner : evicted) {
        used_ -= allocations_.at(owner).bytes;
        allocations_.erase(owner);
    }
    return evicted;
}

MediaQuotaReservation MediaQuotaManager::reserve(
    const std::string& owner_id, std::uint64_t bytes, bool pin_offline) {
    MediaQuotaReservation result;
    result.required_bytes = bytes;
    result.pinned_bytes = pinned_;
    result.used_bytes = used_;
    result.available_bytes = (capacity_ > used_) ? (capacity_ - used_) : 0;
    if (owner_id.empty() || bytes == 0 || bytes > capacity_ ||
        allocations_.count(owner_id)) {
        result.decision = MediaQuotaDecision::InvalidRequest;
        return result;
    }
    const auto evicted = select_lru_evictions(
        (capacity_ >= bytes) ? (capacity_ - bytes) : 0);
    std::uint64_t projected = used_;
    for (const auto& owner : evicted) {
        projected -= allocations_.at(owner).bytes;
    }
    if (projected + bytes > capacity_) {
        result.decision = MediaQuotaDecision::InsufficientSpace;
        return result;
    }
    for (const auto& owner : evicted) {
        used_ -= allocations_.at(owner).bytes;
        allocations_.erase(owner);
        result.evicted_owners.push_back(owner);
    }
    MediaCacheAllocation allocation;
    allocation.owner_id = owner_id;
    allocation.bytes = bytes;
    allocation.pinned = pin_offline;
    update_touch(allocation);
    allocations_.emplace(owner_id, std::move(allocation));
    used_ += bytes;
    if (pin_offline) pinned_ += bytes;
    result.granted = true;
    result.decision = MediaQuotaDecision::Ok;
    result.used_bytes = used_;
    result.pinned_bytes = pinned_;
    result.available_bytes = capacity_ - used_;
    return result;
}

bool MediaQuotaManager::release(const std::string& owner_id) {
    const auto it = allocations_.find(owner_id);
    if (it == allocations_.end()) return false;
    used_ -= it->second.bytes;
    if (it->second.pinned) pinned_ -= it->second.bytes;
    allocations_.erase(it);
    return true;
}

bool MediaQuotaManager::pin(const std::string& owner_id) {
    const auto it = allocations_.find(owner_id);
    if (it == allocations_.end() || it->second.pinned) return false;
    it->second.pinned = true;
    pinned_ += it->second.bytes;
    return true;
}

bool MediaQuotaManager::unpin(const std::string& owner_id) {
    const auto it = allocations_.find(owner_id);
    if (it == allocations_.end() || !it->second.pinned) return false;
    it->second.pinned = false;
    pinned_ -= it->second.bytes;
    return true;
}

bool MediaQuotaManager::touch(const std::string& owner_id) {
    const auto it = allocations_.find(owner_id);
    if (it == allocations_.end()) return false;
    update_touch(it->second);
    return true;
}

bool MediaQuotaManager::contains(const std::string& owner_id) const {
    return allocations_.count(owner_id) > 0;
}

} // namespace falcon
