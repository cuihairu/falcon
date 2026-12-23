/**
 * @file tray_menu.hpp
 * @brief 托盘右键菜单装配（原型 ui-next 屏「tray-windows」）
 *
 * 从 MainWindow::setup_system_tray 抽出为独立组件：菜单项集（文案/图标/
 * 分隔线/勾选项）是 UI 走查与回归测试的对象，抽出来后 sandbox 走查
 * （dev/ui_sandbox.cpp --tray-windows）与测试共用同一份装配代码——同
 * build_task_context_menu 先例（行右键菜单 d23 轮抽出）。
 *
 * 装配钩子（TrayMenuHooks）：生产传 MainWindow 成员接线；sandbox/测试
 * 传空实现（走查只验形态不触发副作用）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include <functional>

#include <QMenu>
#include <QPair>

class QWidget;

namespace falcon::desktop {

/// 菜单动作钩子：生产接线 MainWindow 成员；sandbox/测试传空实现
struct TrayMenuHooks {
    std::function<void()> toggle_main;               ///< 显示 / 隐藏主界面
    std::function<void()> new_task;                  ///< 新建任务
    std::function<void()> pause_all;                 ///< 全部暂停
    std::function<void()> resume_paused;             ///< 继续已暂停任务
    std::function<QPair<int, int>()> task_action_counts; ///< 可暂停数/可继续数
    std::function<void()> show_code;                 ///< 展示传送码
    std::function<void(bool)> set_float_enabled;     ///< 悬浮速度窗开关（旧布尔语义）
    /// 悬浮速度窗三态策略（0=永久关闭 1=总显示 2=仅下载时显示）：
    /// 设置后托盘项升级为子菜单三选一；float_policy 为构建时当前值读取
    std::function<void(int)> set_float_policy;
    std::function<int()> float_policy;
    /// 开机自动启动开关（false 时 error 写原因，装配方负责回翻勾选）
    std::function<bool(bool, QString*)> set_autostart;
    std::function<void()> open_settings;             ///< 设置
    std::function<void()> quit;                      ///< 退出 Falcon
    std::function<QString()> summary;                 ///< 活动任务数与实时下载速度（菜单展开时读取）
};

/// 装配托盘右键菜单（原型 tray-windows 屏项集）：
/// 显示 / 隐藏主界面 · 新建任务 · 全部暂停 · 展示传送码 ‖ 悬浮速度窗 ·
/// 开机自动启动 ‖ 设置 · 退出 Falcon
/// float_enabled / autostart_enabled 为两个勾选项的初值（生产按实际
/// 状态回填，sandbox/测试传确定性值）。
QMenu* build_tray_menu(QWidget* parent, const TrayMenuHooks& hooks,
                       bool float_enabled = true,
                       bool autostart_enabled = false);

/// 托盘菜单「退出 Falcon」动作的文案：菜单装配与测试按同一常量查找，
/// 文案改动不会让退出路径的回归测试静默失效。
extern const char kTrayQuitActionText[];

}  // namespace falcon::desktop
