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
#include <QObject>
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
 * @brief 中文展示文案（等待中/准备中/下载中/已暂停/已完成/失败/已取消）。
 *
 * 引擎状态名不外露。此前 download_page / download_page_grid /
 * download_page_actions 三处匿名空间各持一份同体拷贝（两份纯死代码），
 * 收口至此；新消费方（task-detail 弹层副标题）直接走这里。
 *
 * 头文件内联是有意的：device 测试 target 直编 flow_dialogs.cpp 而不
 * 链 status_style.cpp（tests CMakeLists 在他方在途改动中，本席不动），
 * 内联让弹层消费方在该链接面下可达；其余 status_* 仍走本 .cpp。
 */
inline QString status_display_text(falcon::TaskStatus status)
{
    switch (status) {
        case falcon::TaskStatus::Pending:    return QObject::tr("等待中");
        case falcon::TaskStatus::Preparing:  return QObject::tr("准备中");
        case falcon::TaskStatus::Downloading: return QObject::tr("下载中");
        case falcon::TaskStatus::Paused:     return QObject::tr("已暂停");
        case falcon::TaskStatus::Completed:  return QObject::tr("已完成");
        case falcon::TaskStatus::Failed:     return QObject::tr("失败");
        case falcon::TaskStatus::Cancelled:  return QObject::tr("已取消");
    }
    return QObject::tr("未知");
}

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
/// Shared by custom-painted widgets. Read at paint time to follow theme changes.
const ThemeTokens& tokens();

} // namespace falcon::desktop::semantic
