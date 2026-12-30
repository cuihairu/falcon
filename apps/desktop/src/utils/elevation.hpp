/**
 * @file elevation.hpp
 * @brief Elevation tier system (themed surface/border, theme-synced)
 *
 * QSS has no box-shadow, and QGraphicsDropShadowEffect produced a square
 * gray fringe below rounded cards. elevation::apply() therefore marks each
 * widget with a tier property and enables WA_StyledBackground, leaving the
 * rounded themed surface/border to express depth. ThemeManager::apply_stylesheet()
 * calls elevation::sync_all() on every theme change so callers never need
 * to restyle anything.
 *
 * Tiers: Card (cards / banners / empty states), Raised (floating interactive
 * surfaces), Popover (popovers).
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
