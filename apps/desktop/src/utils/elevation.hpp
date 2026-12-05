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
 * Tier geometry (matches UI-ELEVATION-001 spec):
 *   - Card:    blur 8,  dy 2 -- cards / banners / empty states
 *   - Raised:  blur 16, dy 4 -- floating interactive surfaces
 *   - Popover: blur 32, dy 8 -- popovers
 *
 * Note: only child widgets can carry the effect. Top-level frameless
 * windows (speed float, menus) render shadows inside their own opaque
 * rect -- attaching the effect there would clip the window content,
 * so no call site applies Popover yet.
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
