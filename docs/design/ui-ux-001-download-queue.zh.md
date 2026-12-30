# UI-UX-001 下载队列与批量操作契约

2026-12-30 · 对应 `docs/design/ui-next/qt-ux-plan.zh.md#ui-ux-001`（F-01、F-02、F-03、F-08）

## 范围与实现锚点

| 关注点 | 实现 | 规则 |
|---|---|---|
| 队列策略（Qt-free） | `apps/desktop/src/services/download_queue_policy.{hpp,cpp}` | `RowStatus`、`Action`、`Density`、`Row`；`actionable_ids`、`action_counts`、`prune_selection`、`failure_summary`、`compact_label`、`prefer_compact_layout` |
| 列表视图 | `apps/desktop/src/pages/download_page.{hpp,cpp}` | 批量按钮按真实可操作数计数，筛选变化裁剪勾选，失败说明贴近文件名，密度切换重算行高，列表与卡片共用 `checked_tasks_` |
| 卡片视图 | `apps/desktop/src/pages/download_page_grid.cpp` | 卡片勾选同步表格行复选框，文件名 tooltip 与状态角标与列表共用失败说明口径 |
| 回归测试 | `apps/desktop/tests/download_queue_policy_test.cpp` | 7 项：策略 4 项 + Qt 页面 3 项，注册在 `falcon_desktop_page_tests` |

## 操作范围与计数

- 批量按钮显示「动作名 + 实际可操作数」，`toolTip` 同时给出数量。可操作集合按可见行与任务能力计算，而不是按勾选总数：
  - `Pause`：仅下载中 / 准备中；
  - `Resume`：仅已暂停；
  - `Retry`：仅失败；
  - `Remove`：所有可见行（执行前保留既有回收站确认）。
- 未勾选时整批动作作用于当前筛选下全部可操作任务；勾选后只作用于「选中 ∩ 可操作」。
- `prune_selection()` 在筛选条件、任务集合或视图模式变化时裁剪范围外勾选，防止后续整批动作触及已被筛掉的任务。
- `select_tasks_` 明确区分「全选」与「取消选择 N」；tooltip 说明未勾选时整批目标与勾选时的作用域。

## 失败说明与恢复路径

- `failure_summary(reason, has_checkpoint)` 将失败原因与恢复提示放在文件名附近：
  - 有断点字节证据（`downloaded_bytes > 0 && total_bytes > downloaded_bytes`）才提示「可从断点继续」；
  - 否则提示「可重新下载」，绝不暗示不存在的断点；
  - 无失败原因时不追加任何提示。
- 详细错误、来源与完整 URL 保留在 `filename_tooltip_text()` 中；右键菜单原有操作不变。
- 列表与卡片共用同一失败说明口径，且共用 `checked_tasks_`；卡片勾选/取消会同步表格行复选框，切换显示样式后视觉勾选与批量目标一致。

## 窄窗与密度

- `Density::Comfortable` / `Density::Compact` 通过状态栏「紧凑 / 舒适」按钮切换，`row_density()` 可查询。
- `prefer_compact_layout(viewport_width, density, threshold=900)`：舒适档在窄窗自动紧凑，紧凑档始终紧凑。
- `compact_label()` 在窄列截断长文件名时保留多段扩展名（`.tar.gz`、`.tar.bz2`、`.tar.xz`、`.tar.zst`、`.zip.001`、`.7z.001`）并保留开头片段；完整文件名可在 tooltip 查阅。
- 行高统一由 `row_height_for_current_density()` 计算：紧凑 42px，舒适 56px（已完成视图 53px）；切换密度时重算所有既有任务行与设备间传输行，避免从紧凑切回舒适残留 42px。

## 验证与诚实边界

- 验证：`ctest -R "DownloadQueuePolicyTest\\.|DownloadPage"` 41/41 通过（含混合选择下暂停只命中下载中任务、失败筛选后重试计数与空态、长文件名舒适/紧凑两档、卡片与列表共享勾选与失败说明、筛选裁剪勾选）。
- 本地验证基于 Windows MSVC Ninja + Qt 6 offscreen 的 `falcon_desktop_page_tests`；系统缩放、高对比度、深色主题实机与跨屏交互仍属 `UI-RD-002` 整体桌面验收范围，本任务不虚报这些环境的通过结论。
- 容量、百分比、进度条与剩余时间的版式合并（`F-01` 的视觉排布部分）与深色下未选框轮廓涉及 QSS 与实机主题走查，仍待后续 UI 验收；本任务聚焦操作范围、计数、失败原因、恢复提示与密度策略的可测契约。
