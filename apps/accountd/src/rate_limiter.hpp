/**
 * @file rate_limiter.hpp
 * @brief 进程内滑动窗口限频器（V1 形态；多实例按实例独立生效——
 *        §1 已知形态限制，不为限频引入共享存储）。窗口判定走注入
 *        Clock，测试推进时钟即可过期窗口
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include "clock.hpp"

#include <cstdint>
#include <deque>
#include <map>
#include <string>

namespace falcon::accountd {

class RateLimiter
{
public:
    explicit RateLimiter(const Clock& clock) : clock_(clock) {}

    /// 记一次命中并判定是否放行（滑动窗口内第 limit+1 次即拒绝；
    /// 拒绝时不记账——被拒请求不占后续额度）
    bool allow(const std::string& key, std::int64_t limit,
               std::int64_t window_s);

    /// 距窗口最老一次命中滑出还差多少秒（429 响应的 Retry-After；
    /// 窗口空则 0）。必须在 allow() 返回 false 后调用
    std::int64_t retry_after_s(const std::string& key,
                               std::int64_t window_s) const;

private:
    const Clock& clock_;
    std::map<std::string, std::deque<std::int64_t>> hits_;
};

} // namespace falcon::accountd
