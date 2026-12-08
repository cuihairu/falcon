/**
 * @file clock.hpp
 * @brief 时钟接缝（A11/§4：限频与 TTL 全部走注入时钟，测试可推进
 *        时钟过期窗口——不设 reset 钩子）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <cstdint>

namespace falcon::accountd {

class Clock
{
public:
    virtual ~Clock() = default;

    /// Unix 时间（秒）
    virtual std::int64_t now_s() const = 0;
};

/// 生产时钟：system_clock
class SystemClock final : public Clock
{
public:
    std::int64_t now_s() const override;
};

} // namespace falcon::accountd
