# UI-ELEVATION-001 证据：Qt 界面向 ui-next 原型观感收口（六项）

本目录为 todo `UI-ELEVATION-001`（海拔系统 / 真分段控件 / 空态升级 /
语义色 / hover 补齐 / 排版层级）的验收证据：真实 `falcon-desktop` 二进制
在三家族（Warm Console II / Cold Utility II / Graphite Emerald）× 亮暗
两模式下的窗口截图，共 6 张，与 `ui-rd-002` 同角度（默认启动布局）、
同窗口尺寸（1200×800），可直接前后对比。

> **视觉类条目待用户亲验**：本目录只提供截图与像素自检记录，不做任何
> 「视觉通过」结论。

## 截图清单

| 文件 | 家族 | 模式 |
|------|------|------|
| `theme_warm_light.png` | Warm Console II | 亮色 |
| `theme_warm_dark.png` | Warm Console II | 深色 |
| `theme_cold_light.png` | Cold Utility II | 亮色 |
| `theme_cold_dark.png` | Cold Utility II | 深色 |
| `theme_graphite_light.png` | Graphite Emerald | 亮色 |
| `theme_graphite_dark.png` | Graphite Emerald | 深色 |

全部 1200×800，摄于 2026-12-05（六项改动全部落地后的二进制，
commit `2ba4716`…`1adbf58`）。

## 本批可见变化（对照 ui-rd-002 旧图）

1. **海拔系统**：hero/统计卡/任务卡/空态卡挂 `QGraphicsDropShadowEffect`
   三级阴影（卡 0/2/8、悬浮 0/4/16、弹层 0/8/32），颜色随主题 token
   （亮色按家族中性色着色，暗色纯黑），`ThemeManager::apply_stylesheet`
   统一重建。卡片边缘可见柔和投影。
2. **真分段控件**：工具行「下载中|已完成」选中段 accent 实底 +
   accent_text 字色（旧版是描边按钮对），hover 有 accent_hover 反馈。
3. **空态升级**：下载页空态卡内 accent-soft 圆角图标盘（Lucide
   download 线性图标）+ accent 实底「新建下载」引导按钮；回收站空态
   同款图标盘（无引导动作）；云盘空态升级为大空卡 + 图标盘 + 主按钮。
4. **语义色**：`success`/`warn` token（浅 `#15803d`/`#b45309`、深
   `#4ade80`/`#fbbf24`）+ 既有 `danger` 组成三组语义 token；表格状态列
   按状态着色（theme 切换经 `TaskTableWidget::event(StyleChange)` 重涂），
   网格卡状态行走 QSS `taskStatus` 属性选择器。空态截图无任务行，
   状态色请在有任务时观察（`theme_manager_test` 有映射断言）。
5. **hover 补齐**：`#taskCard`/`#summaryCard` hover 微亮底，数据表行
   hover 全表通用（`QTableWidget/View::item:hover`）。
6. **排版层级**：统计数字升 28px/700 display 档（新 `#statValue`，
   `summaryValue` 留给旧字形标签），hero 标题 700、副标题 400 显式分层；
   QSS 头部字号刻度更新为五档。

## 方法

与 `ui-rd-002` 完全一致：

- Xvfb `:95`，屏幕 1400×900×24（无窗口管理器）
- 真实二进制 `build-desktop/bin/falcon-desktop`
- 每次启动前用隔离的临时 `XDG_CONFIG_HOME` 预置 `FalconTeam/Falcon.conf`：
  `[desktop] theme_family=<warm|cold|graphite>` + `theme_mode=<light|dark>`
- `xdotool search --onlyvisible --pid` 取 WIDTH≥1000 的主窗口，
  `sleep 2` 后 `import -window` 截图

## 像素自检（2026-12-05 本批）

对每张截图侧栏区（x 0–60，y 100–700 采样）取**众数色**（6 色量化直方
图计数第一），与 `apps/desktop/src/utils/theme_tokens.hpp` 的 `window`
token 对照：

| 组合 | 实测众数色 | token 期望 | 结果 |
|------|-----------|-----------|------|
| warm/light | `#f7f5f2` | `0xf7,0xf5,0xf2` | 命中 |
| warm/dark | `#16120f` | `0x16,0x12,0x0f` | 命中 |
| cold/light | `#f4f6f8` | `0xf4,0xf6,0xf8` | 命中 |
| cold/dark | `#131519` | `0x13,0x15,0x19` | 命中 |
| graphite/light | `#f4f7f5` | `0xf4,0xf7,0xf5` | 命中 |
| graphite/dark | `#0f1214` | `0x0f,0x12,0x14` | 命中 |

六张全部精确命中对应 (family, mode) 的窗口底色 token，无串色
（Warm 鲑橙 / Cold 蓝 / Graphite 绿 accent 互不残留；见
`theme_graphite_dark.png` 分段选中段与引导按钮均为翡翠绿）。

## 测试

`falcon_desktop_theme_tests`（13 用例全绿）新增断言：

- `ShadowTokensVaryByModeAndFamily`：海拔三档 token 亮暗 tint/alpha
- `ElevationRecolorsOnThemeSwitch`：`apply()`/`sync_all()` 几何与换色契约
- `SemanticTokensVaryByMode`：success/warn 原型值、accent_soft 派生
- `StatusStyleMapsStatusToSemanticTokens`：TaskStatus → QSS key/语义色映射
