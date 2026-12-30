# UI-UX-005 新建下载与文件详情契约

2026-12-30 · [计划](../design/ui-next/qt-ux-plan.zh.md#ui-ux-005) · [逐屏核对](ui-next/qt-parity.zh.md#我的下载)

## 新建下载高级选项

Qt-free 事实源 `apps/desktop/src/services/download_dialog_policy.{hpp,cpp}`：
- `AdvancedOptions` 覆盖 6 项高级字段（连接数、做种份额比、做种时长、User Agent、Referer、Cookies）；`changed_count(current, defaults)` 逐字段与基线比较，`advanced_toggle_label(changed)` 在 `changed=0` 时保持「高级选项」原文，否则给出「高级选项 · 已改 N 项」。
- `AddDownloadDialog` 的 `QToolButton` 可键盘切换展开/收起；字段变更实时刷新计数，宿主预填默认值（如 `set_default_connections`、`set_seed_defaults`、`set_request_*`）同步更新基线，不把宿主预填误算作用户改动。收起后仍显示已改项数。

## 文件详情校验状态

`verification_state(has_report, metadata_known, verdict)` 与 `verification_label()` 区分五态：

| 场景 | 文案 |
|---|---|
| 无校验报告且元数据已知 | 未设置校验 |
| 无校验报告且元数据未知（等待中、大小为 0） | 等待元数据 |
| 校验进行中 | `<算法> · 校验中` |
| 校验通过 | `<算法> · 通过` + 一致校验值 |
| 校验失败 | `<算法> · 失败` + 期望/实际分行 |

详情头维持「文件名 · 状态 · 速度 · 剩余时间」顺序，仅下载中且存在速度与剩余估算时追加动态段；暂停/完成/失败不显示瞬时速度噪音。

## 验证

- Qt-free `DownloadDialogPolicyTest` 2 项（改动计数与收起标签、五态区分）。
- Qt `AddDownloadDialogTest` 4 项（几何与页脚可达、User Agent 纯输入框、高级选项展开/收起、收起后已改项数）。
- Qt `TaskDetailDialogTest` 8 项（含 `VerificationDistinguishesUnsetAwaitingMetadataAndFailure` 与既有副标题/大小/校验中/按钮门控）。
- `ctest -L UI-UX-005` 6/6；含详情对话框共 14/14；桌面全标签联合回归 80/80 通过。

## 诚实边界

校验值仍依赖协议层发布（旧 daemon 无校验源时显示「未设置校验」或「等待元数据」，不推断校验通过）；详情中的连接来源与进度均取自同一任务快照，不伪造元数据。
