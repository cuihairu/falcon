/**
 * @file tray_badge_policy.cpp
 * @brief UI-UX-007 tray badge geometry and status summary implementation
 */

#include "tray_badge_policy.hpp"

namespace falcon::desktop::tray_badge_policy {

Geometry geometry()
{
    return Geometry{};
}

bool fits_inside(int size_px, const Geometry& value)
{
    if (size_px <= 0 || value.radius_ratio <= 0.0 || value.ring_width_ratio < 0.0) {
        return false;
    }
    const double outer = value.center_ratio + value.radius_ratio +
                         value.ring_width_ratio / 2.0;
    return outer <= 1.0 + 1e-9;
}

std::string summary(State state, int count, const std::string& speed_text)
{
    const int safe_count = count > 0 ? count : 0;
    switch (state) {
        case State::Idle:
            return "空闲 · 暂无下载任务";
        case State::Downloading:
            return std::to_string(safe_count) + " 个任务下载中 · " +
                   (speed_text.empty() ? "0 B/s" : speed_text);
        case State::Paused:
            return std::to_string(safe_count) + " 个任务已暂停";
        case State::Completed:
            return std::to_string(safe_count) + " 个任务已完成";
    }
    return "空闲 · 暂无下载任务";
}

} // namespace falcon::desktop::tray_badge_policy
