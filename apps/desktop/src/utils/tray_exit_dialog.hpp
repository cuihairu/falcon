/**
 * @file tray_exit_dialog.hpp
 * @brief UI-UX-009 no-system-tray exit confirmation dialog
 */

#pragma once

#include <services/linux_tray_exit_policy.hpp>

class QWidget;

namespace falcon::desktop {

/// 展示「退出 Falcon？」三选一对话框；返回用户明确选择
linux_tray_exit_policy::Choice confirm_exit_without_tray(QWidget* parent);

} // namespace falcon::desktop
