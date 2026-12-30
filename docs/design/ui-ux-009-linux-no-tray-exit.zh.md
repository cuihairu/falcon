# UI-UX-009 Linux 无系统托盘退出确认契约

2026-12-30 · [原型入口](ui-next/linux-desktop.html) · [逐屏核对](ui-next/qt-parity.zh.md#系统集成与弹层)

## 触发条件与三选一

Qt-free 事实源 `apps/desktop/src/services/linux_tray_exit_policy.{hpp,cpp}`：

| 条件 | 行为 |
|---|---|
| `close_to_tray=false` | 不询问，保存设置并接受关闭 |
| `close_to_tray=true` 且 `QSystemTrayIcon::isSystemTrayAvailable()` 与 `system_tray_->isVisible()` 均为真 | 隐藏主窗，`closeEvent` ignore（既有行为） |
| `close_to_tray=true` 但无可用托盘（如未启用状态图标扩展的 GNOME） | 弹「退出 Falcon？」三选一，默认「取消」 |

`prompt_required(tray_available, close_to_tray)` 仅在 `close_to_tray && !tray_available` 时返回真；`make_prompt()` 与原型文案对齐但将「停止本次模拟传输」改为生产语义「退出后将停止本次传输」；`fallback_notice()` 提供「当前桌面未提供状态图标。可最小化窗口，关闭时会询问是否退出。」的诚实说明。`choice_from_button(0/1/2)` 映射 `Cancel`/`Minimize`/`Exit`，其余值一律 `Cancel`。

## Qt 接线

- `apps/desktop/src/utils/tray_exit_dialog.{hpp,cpp}`：`QMessageBox`（`objectName="noTrayExitDialog"`）三个自定义按钮 `取消`（RejectRole，默认按钮）/ `最小化`（ActionRole）/ `退出`（AcceptRole），按 `clickedButton()` 返回明确选择，不使用 `QMessageBox::exec()` 的 `StandardButton` 枚举猜测。
- `apps/desktop/src/main_window_runtime.cpp::closeEvent()`：先判托盘可用性，再按 `exit_confirmation_hook_`（生产默认 `confirm_exit_without_tray`）裁决：
  - `Cancel`：`event->ignore()`，窗口与任务保持不变。
  - `Minimize`：`event->ignore()` 后 `hide()`，保持任务运行且不走退出保存分支。
  - `Exit`：`save_settings()` 后 `event->accept()`。
- `MainWindow::exit_confirmation_hook_` 与既有 `notification_sound_hook_` 同口径，供真主窗测试注入选择，避免模态框挂起。

## 诚实边界

- 8 种 Linux 桌面（GNOME/KDE/XFCE/MATE/Cinnamon/Plasma/LXQt/Ubuntu）的状态图标位置、菜单布局与高分屏缩放仍依赖 Linux 图形会话实机核对；本项只完成无托盘退出确认这一可工程化部分，不把 Windows/offscreen 构建结果当成 8 种桌面视觉验收通过。
- 原型菜单的「显示/隐藏主窗口」「全部暂停」「继续已暂停任务」复用既有托盘菜单装配；无托盘时这些入口不可用，主窗口本身仍可操作。

## 验证

- Qt-free：`LinuxTrayExitPolicyTest` 3 项（触发真值表、三按钮文案与诚实提示、按钮序号映射）。
- Qt 对话框：`TrayExitDialogTest` 3 项（自动点击三个按钮，验证对象名、默认按钮为取消及返回值）。
- MainWindow 集成：`MainWindowNoTrayExitTest.ConfirmCancelMinimizeAndExit` 1 项（真 `closeEvent` 三种选择的 accept/ignore/visible 行为）。
- `ctest -L UI-UX-009` 7/7；桌面联合回归 75/75（排除本机环境态 `AutostartTest.RoundTripEnableDisable`）、feature flags 相关 16/16 通过。
