#include <falcon/connects/discovery.hpp>

#include <algorithm>

namespace falcon::connects {

CandidateDirectory::CandidateDirectory(std::chrono::milliseconds ttl) : ttl_(ttl) {}

bool CandidateDirectory::announce(
    const std::array<std::uint8_t, kIdentityKeyBytes>& device_public_key,
    const std::string& address,
    std::chrono::steady_clock::time_point now) {
    auto it = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
        return entry.endpoint.address == address
            && entry.endpoint.device_public_key == device_public_key;
    });
    if (it != entries_.end()) {
        it->endpoint.announced_at = now;  // 重复公告刷新，不新增
        return false;
    }
    entries_.push_back(Entry{CandidateEndpoint{device_public_key, address, now}});
    return true;
}

std::vector<CandidateEndpoint> CandidateDirectory::candidates_for(
    const std::array<std::uint8_t, kIdentityKeyBytes>& device_public_key,
    std::chrono::steady_clock::time_point now) const {
    std::vector<CandidateEndpoint> result;
    for (const auto& entry : entries_) {
        if (entry.endpoint.device_public_key != device_public_key) continue;
        if (now - entry.endpoint.announced_at > ttl_) continue;  // 过期不返回
        result.push_back(entry.endpoint);
    }
    std::sort(result.begin(), result.end(), [](const CandidateEndpoint& a, const CandidateEndpoint& b) {
        return a.announced_at > b.announced_at;
    });
    return result;
}  // GCOVR_EXCL_LINE

PruneResult CandidateDirectory::prune(std::chrono::steady_clock::time_point now) {
    PruneResult result;
    const auto before = entries_.size();
    entries_.erase(
        std::remove_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
            return now - entry.endpoint.announced_at > ttl_;
        }),
        entries_.end());
    result.expired_removed = before - entries_.size();
    return result;
}

}  // namespace falcon::connects
