/**
 * @file status_style.hpp
 * @brief Semantic status coloring seam (tokens -> UI status surfaces)
 *
 * Maps falcon::TaskStatus to semantic token colors / QSS attribute keys.
 * The token snapshot is synced by ThemeManager::apply_stylesheet() (same
 * flow as elevation), so consumers never query the ThemeManager instance
 * and never hardcode colors.
 *
 * QSS consumption path: grid card status labels carry the "taskStatus"
 * dynamic property (status_key) matched by attribute selectors in
 * fluent_*.qss. Table cells (QTableWidgetItem) cannot be styled per-item
 * by QSS, so download_page paints them via status_color() and
 * TaskTableWidget re-applies colors on QEvent::StyleChange (theme
 * switches) using the status stored in Qt::UserRole + 1.
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#pragma once

#include "theme_tokens.hpp"

#include <QColor>
#include <QString>

#include <falcon/event_listener.hpp>

class QVariant;

namespace falcon::desktop::semantic {

/** Item data role carrying the falcon::TaskStatus on table status cells. */
constexpr int kStatusDataRole = Qt::UserRole + 1;

/**
 * @brief QSS attribute-selector key for a task status.
 *
 * Values: "done" / "failed" / "warn" / "running" / "idle" (idle has no
 * QSS rule -- labels keep their default color).
 */
QString status_key(falcon::TaskStatus status);

/**
 * @brief Badge text color for a task status, per the prototype `.tag.*` roles.
 *
 * Downloading maps to the info blue (.tag.info), paused/cancelled to the
 * neutral secondary text (.tag.gray), completed to success and failed to
 * danger. Used by the download table only; grid cards deliberately keep
 * plain text for the downloading state and style via QSS instead.
 */
QColor status_color(falcon::TaskStatus status);

/**
 * @brief Soft plate color for a table status badge from the current tokens.
 *
 * The low-alpha plate behind the badge pill (grid cards use the QSS
 * {{*_soft}} tokens; table badges read this accessor since table items
 * bypass QSS). Paused/cancelled and idle statuses return the neutral
 * track plate; downloading returns the info soft plate.
 */
QColor status_soft_color(falcon::TaskStatus status);

/**
 * @brief Status from the QVariant stored under kStatusDataRole.
 *
 * Invalid or out-of-range values fall back to TaskStatus::Pending.
 */
falcon::TaskStatus status_from_variant(const QVariant& value);

/**
 * @brief Sync the token snapshot used by status_color().
 *
 * Called by ThemeManager::apply_stylesheet(); must run before any
 * consumer paints with the new theme.
 */
void set_current_tokens(const ThemeTokens& tokens);

} // namespace falcon::desktop::semantic
