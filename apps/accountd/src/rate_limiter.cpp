/**
 * @file rate_limiter.cpp
 * @brief 滑动窗口限频实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "rate_limiter.hpp"

namespace falcon::accountd {

bool RateLimiter::allow(const std::string& key, std::int64_t limit,
                        std::int64_t window_s)
{
    const std::int64_t now = clock_.now_s();
    auto& dq = hits_[key];
    while (!dq.empty() && dq.front() <= now - window_s) {
        dq.pop_front();
    }
    if (static_cast<std::int64_t>(dq.size()) >= limit) {
        return false;
    }
    dq.push_back(now);
    return true;
}

std::int64_t RateLimiter::retry_after_s(const std::string& key,
                                        std::int64_t window_s) const
{
    const auto it = hits_.find(key);
    if (it == hits_.end() || it->second.empty()) {
        return 0;
    }
    const std::int64_t now = clock_.now_s();
    const std::int64_t oldest = it->second.front();
    std::int64_t remain = oldest + window_s - now;
    if (remain < 0) {
        remain = 0;
    }
    return remain;
}

} // namespace falcon::accountd
