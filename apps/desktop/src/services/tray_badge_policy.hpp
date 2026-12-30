/**
 * @file tray_badge_policy.hpp
 * @brief UI-UX-007 Qt-free Windows tray badge geometry and status summary policy
 */

#pragma once

#include <cstdint>
#include <string>

namespace falcon::desktop::tray_badge_policy {

enum class State { Idle, Downloading, Paused, Completed };

/// Prototype-aligned badge geometry in a 32-unit canvas (cx=22, cy=22, r=9,
/// stroke=2): outer ring reaches exactly the right/bottom edge and never clips.
struct Geometry {
    double center_ratio = 22.0 / 32.0;
    double radius_ratio = 9.0 / 32.0;
    double ring_width_ratio = 2.0 / 32.0;
};

Geometry geometry();

/// Outer circle (including half the stroke) stays within [0, side].
bool fits_inside(int size_px, const Geometry& value = geometry());

/// Status summary shown in the tray menu header; speed_text is preformatted
/// by the caller (e.g. "22.8 MB/s") only for Downloading.
std::string summary(State state, int count, const std::string& speed_text);

} // namespace falcon::desktop::tray_badge_policy
