/**
 * @file clock.cpp
 * @brief 系统时钟实现（unix 秒）
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "clock.hpp"

#include <chrono>

namespace falcon::accountd {

int64_t SystemClock::now_s() const
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

} // namespace falcon::accountd
