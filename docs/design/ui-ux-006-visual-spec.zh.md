# UI-UX-006 视觉规范与跨页离屏审计契约

2026-12-30 · [计划](ui-next/qt-ux-plan.zh.md#ui-ux-006) · [逐屏核对](ui-next/qt-parity.zh.md)

## Qt-free 规范事实源

`apps/desktop/src/services/visual_spec_policy.{hpp,cpp}` 给出可判定阈值与 WCAG 2.1 对比度计算：

| 项目 | 契约 |
|---|---|
| 主交互控件最小高度 | 32 逻辑像素（`min_interactive_height()`） |
| 文本对比度 | ≥ 4.5:1（`min_text_contrast()`） |
| UI 图形/状态色对比度 | ≥ 3.0:1（`min_ui_contrast()`） |
| 字号刻度 | caption 12 / secondary 14 / body 15 / heading 16 / title 20 / display 24 |
| 缩放审计档位 | 100% / 125% / 150% / 200% |
| 对比度算法 | sRGB 相对亮度 `(L_lighter + 0.05) / (L_darker + 0.05)` |

`audit_contrast(pairs, failures)` 输出全部不达标配对名，避免只报第一处。

## 主题、QSS 与点击区落地

- `ThemeManager` 7 主题家族 × 深浅 14 组合：逐组审计 `text/window`、`text/card`、`text_secondary/card`、`accent_text/accent`（文本 4.5:1）与 `danger/card`、`success/card`、`warn/card`（图形 3.0:1）。
- 两份 QSS（`fluent_light.qss` / `fluent_dark.qss`）成对维护：交互控件最小高度由 28/29/30px 统一提升到 32px；主按钮 `QPushButton#primaryButton` 增加 `min-height: 32px;`；高级选项展开钮新增 `advancedOptionsToggle` 对象名及 32px 点击区、hover 与 `:focus` 规则。
- QSS 卫生检查先剔除 `/* ... */` 注释再检测未解析 `{{token}}`，并断言保留 `:focus` 键盘焦点规则、不残留 28/29/30px 旧阈值。
- 行内紧凑筛选标签、表格行内图标钮等按原型保持较小高度，审计仅要求其在四档缩放下不退化为 0 高度；32px 约束面向主操作与可展开控件，不把原型中的密集表格强行撑高。

## 验证

- Qt-free `VisualSpecPolicyTest` 3 项（WCAG 参考值、低对比度拒绝与配对名报告、排版/缩放/点击区契约）。
- Qt `VisualSpecAuditTest` 3 项 × 4 缩放档位：`AllFourteenThemeCombinationsPassContrastAndQssHygiene`、`PrimaryInteractiveControlsMeetMinimumHitArea`（高级选项展开钮与主操作按钮 ≥ 32px，设置页可见按钮不退化为空高度）、`ScaleFactorMatchesAuditTargetAndHandlesLongChinese`（`QT_SCALE_FACTOR` 与目标档位一致、长中文文件名对话框不塌缩）。
- `ctest -L UI-UX-006` 7/7 通过；桌面全标签联合回归 91/91 通过（排除本机已有自启动项导致的 `AutostartTest.RoundTripEnableDisable` 环境态用例）。

## 诚实边界

本项完成的是可自动化判定的规范审计：对比度、QSS token 与焦点规则、主控件点击区和 100–200% 离屏缩放布局。窗口尺寸手工截图对照、深色未选态主观判断、跨屏切换观感与用户视觉签收仍依赖真实图形会话，并入 `UI-RD-002`；不以离屏审计或编译通过替代用户验收。
