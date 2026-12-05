/**
 * @file elevation.hpp
 * @brief Elevation shadow system (QGraphicsDropShadowEffect, theme-synced)
 *
 * QSS has no box-shadow, so the ui-next prototype's depth tiers are
 * reproduced with per-widget QGraphicsDropShadowEffect attached through
 * elevation::apply(). The shadow geometry (blur/offset) is fixed per
 * tier; the color comes from ThemeTokens::shadow_* and is re-set on
 * every theme change by ThemeManager::apply_stylesheet() calling
 * elevation::sync_all() -- callers never need to restyle anything.
 *
 * Tier geometry (UI-ELEVATION-001 fourth-round visibility retune):
 *   - Card:    blur 18, dy 3  -- cards / banners / empty states
 *   - Raised:  blur 36, dy 10 -- floating interactive surfaces
 *   - Popover: blur 56, dy 16 -- popovers
 *
 * Note: only child widgets can carry the effect. Top-level frameless
 * windows (speed float) render shadows inside their own opaque rect, so
 * their Popover-tier card paints the shadow against the window's own
 * background rather than the desktop.
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#pragma once

#include "theme_tokens.hpp"

class QWidget;

namespace falcon::desktop::elevation {

/** Depth tiers, weakest to strongest. */
enum class Level {
    Card,    ///< cards / banners / empty states (blur 8, dy 2)
    Raised,  ///< floating interactive surfaces (blur 16, dy 4)
    Popover, ///< popovers (blur 32, dy 8)
};

/**
 * @brief Attach a themed drop shadow of the given tier to a widget.
 *
 * Safe to call once per widget at construction time; the effect is
 * owned by the widget and recolored automatically on theme switches.
 */
void apply(QWidget* widget, Level level);

/**
 * @brief Recolor every widget registered via apply() to the given tokens.
 *
 * Called by ThemeManager::apply_stylesheet(); widgets whose tokens are
 * stale keep the previous tint only until the next theme application.
 */
void sync_all(const ThemeTokens& tokens);

} // namespace falcon::desktop::elevation
