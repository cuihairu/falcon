# UI-UX-007 Windows 系统托盘状态角标与预览同步契约

2026-12-30 · [逐屏核对](../design/ui-next/qt-parity.zh.md#系统集成与弹层) · [原型屏 30](../design/ui-next/index.html?screen=tray-windows) · 来源提交 `71e94575`

## 差异与修复

原型屏 30 将托盘角标改为 32 单位画布内的内嵌徽标：中心 `(22, 22)`、半径 `9`、白色描边 `2`，外缘恰好落在右下边界内，示例与 16 px 任务栏预览共用同一字形。Qt 原有角标中心 `0.86 × side`、半径 `0.205 × side`，外缘约 `1.065 × side`，在 16/20/24/32 像素托盘尺寸下被裁切。

Qt-free 事实源 `apps/desktop/src/services/tray_badge_policy.{hpp,cpp}`：

- `geometry()` 固定 `center_ratio = 22/32`、`radius_ratio = 9/32`、`ring_width_ratio = 2/32`；`fits_inside()` 校验中心 + 半径 + 半描边 ≤ 1，旧几何被判越界。
- `summary(State, count, speed_text)` 统一四态摘要：`空闲 · 暂无下载任务`、`N 个任务下载中 · <速度>`、`N 个任务已暂停`、`N 个任务已完成`。

`apps/desktop/src/widgets/tray_status.cpp` 按该几何与字形重绘：

- 状态色对齐原型：下载 `#1463d6`、暂停 `#f5ad29`、完成 `#098448`；白环 `#ffffff`；暂停双竖线用深色 `#422400` 以保证琥珀底上的对比度。
- 下载向下箭头、暂停双竖线、完成对勾按 `u = radius`（9/32 边长）归一化，与原型 32 单位路径同构；Idle 保持素 logo。
- 新增 `tray_status_summary()`；`main_window_runtime.cpp` 的 `hooks.summary` 改用它，使 `tray_menu.cpp` 的 `trayMenuSummary` 与真实任务快照、速度联动。`aboutToShow` 仍按真实 `task_action_counts()` 同步「全部暂停」「继续已暂停任务」的计数与可用态，不做伪造预览。

## 验证与诚实边界

- Qt-free：`TrayBadgePolicyTest` 2 项（16/20/24/32/64/128 全不越界、旧几何判越界、四态摘要）。
- Qt：`TrayBadgeTest`、`TrayIconTest`（色值钉住、右下角不裁切、四态两两互异、Idle 无徽标）、`TrayStatusSummaryTest`、`TrayMenuPreviewTest`（摘要与暂停/继续动作同步）。`ctest -L UI-UX-007` 12/12。
- 托盘与下载页联合 68/68（排除本机已有自启动项导致的 `AutostartTest.RoundTripEnableDisable` 环境态用例）。
- 渲染几何与菜单状态已用 offscreen 像素/控件断言验证；Windows 真实任务栏 16/20/24/32 像素与高分屏观感仍需实机目视核对，归 `UI-RD-002`。原型中的状态切换按钮仅是演示，生产托盘菜单以真实快照为准。
