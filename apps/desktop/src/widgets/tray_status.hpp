/**
 * @file tray_status.hpp
 * @brief 托盘状态面（todo UI-TRAY-001）：空闲/下载/暂停/完成四态
 *
 * 派生规则（对最近一轮任务快照求值，优先级从高到低）：
 *  - 有任务处于 Pending/Preparing/Downloading → Downloading（排队也算在工作）
 *  - 否则有任务 Paused → Paused
 *  - 否则有任务 Completed → Completed
 *  - 否则（无任务，或只剩 Failed/Cancelled）→ Idle
 *
 * 图标 = 应用 logo + 状态徽标（右下角彩色圆点内嵌白色字形）；
 * Idle 恒为素 logo。徽标色与字形经 tray_badge_color()/渲染产物供测试，
 * 渲染不依赖平台（offscreen 可出图），Windows 托盘观感另行走查。
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#pragma once

#include <QColor>
#include <QIcon>
#include <QString>

#include <vector>

#include <rpc/rpc_snapshots.hpp>

namespace falcon::desktop {

/// 托盘四态（todo UI-TRAY-001）
enum class TrayActivity {
    Idle,        ///< 空闲：无任务，或只剩失败/取消的终态
    Downloading, ///< 下载中：有任务在排队/取信息/下载
    Paused,      ///< 已暂停：无活动任务但有暂停任务
    Completed    ///< 有完成：无活动/暂停任务且至少一个任务完成
};

/// 从最近一轮任务快照派生托盘状态（见文件头规则）
TrayActivity tray_activity(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks);

/// 状态徽标颜色（Downloading 蓝 / Paused 琥珀 / Completed 绿 / Idle 无徽标）
QColor tray_badge_color(TrayActivity activity);

/// 状态单行标签（空闲 / 下载中 / 已暂停 / 有完成），供 tooltip 与测试
QString tray_activity_label(TrayActivity activity);

/// 托盘 tooltip：状态、活动计数与下载速度（下载中时显示速度）
QString tray_tooltip_text(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks,
                          std::uint64_t download_speed = 0);

/// 托盘菜单头状态摘要（UI-UX-007：空闲/下载中/已暂停/已完成，与原型同口径）
QString tray_status_summary(const std::vector<falcon::daemon::rpc::TaskSnapshot>& tasks,
                            std::uint64_t download_speed = 0);

/// Tray icon built from the Falcon app logo and a status badge.
/// size_px controls the rendered edge length.
QIcon tray_icon(TrayActivity activity, int size_px = 128);

}  // namespace falcon::desktop
