# UI-ELEVATION-001 证据：Qt 界面向 ui-next 原型观感收口（六项 + 二次像素级收口）

本目录为 todo `UI-ELEVATION-001`（海拔系统 / 真分段控件 / 空态升级 /
语义色 / hover 补齐 / 排版层级 + 2026-12-05 二次收口）的验收证据：
真实 `falcon-desktop` 二进制在三家族（Warm Console II / Cold Utility II /
Graphite Emerald）× 亮暗两模式下的窗口截图，共 6 张，与 `ui-rd-002`
同角度（默认启动布局）、同窗口尺寸（1200×800），可直接前后对比。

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

全部 1200×800。首摄 2026-12-05（六项改动后，commit `2ba4716`…`1adbf58`）；
**重摄 2026-12-05 二次收口后**（`22a0ffa`…`bc40bbd`，本目录当前内容即
二次收口版）。

## 二次收口（用户复检「差距太大」后，2026-12-05）

对照 `docs/design/ui-next/styles.css` 逐 token 搬运，五枚 code commit：

1. **阴影原型值**（`22a0ffa`）：卡片影 = `--shadow` 第 1 层
   （0/1/3，α0.07 家族中性色）；弹层影 = `--shadow-pop`（0/12/40）；
   悬浮影 = `.modal`（0/24/60）；暗色卡影 α 逐家族 0.35/0.4/0.45、
   弹层 0.6（与原型逐块一致）。
2. **弹层影真挂点**（`ff0faae`）：悬浮速度窗（原型 `.fly-speed`，其
   box-shadow 即 `--shadow-pop`）改为透明窗体 + 不透明卡片子件包裹，
   卡片挂 Popover 海拔级随 `sync_all` 换色。探针实证：QSS 画在透明
   顶层自身不落盘（旧注释结论），挪到子件后 grab 路径完整落盘
   （角部 α=0、卡片实底、阴影正常合成）；Xvfb 无合成器透明区呈黑，
   真桌面由窗口管理器透出下层。窗宽 = 档位 + 阴影出血（40/28/40/52）。
3. **色板 token 逐个搬运**（`7d16c5e`）：新增 `--card-hover`/
   `--accent-ring`/`--track`/`--logo`/`--info` 五 token；`--err` 修为
   `#b91c1c`（亮）/`#f87171`（暗，跨家族恒定）；warm 亮色全家
   （window `#f6f4f1`/text `#292524`/divider `#e7e5e4`/control-bg
   `#edeae5`/hover-bg `#f5f2ee` 等）由手调值修为原型精确值；卡片描边
   两模式均改挂 `--border` 角色（原误挂 `--divider`）。QSS 消费
   `card_hover`（卡片悬停实底，替代 overlay hack）与 `track`（进度槽）。
4. **排版/间距 token**（`bc40bbd`）：`ThemeTypography`
   （11/12/13/14/18/22px）+ `ThemeSpacing`（gap 2/6/8/14、按钮 padding
   7×14、卡片 16×18）逐值取自原型；QSS 经 `{{font_*}}`/
   `{{pad_control_*}}` 消费——基准 14→13px（原型 body）、页头标题
   20→18px/700（`.page-head h1`）、统计数字 28→22px/700（`.num`，
   一稿 28px display 档按原型退役）、节标题 16→14px/700、品牌 15px/700、
   任务文件名 13px/600、主按钮 padding 7px 14px（`.btn`）。
5. **截图与本 README**（本 commit）。

## 本批可见变化（对照 ui-rd-002 旧图）

1. **海拔系统**：hero/统计卡/任务卡/空态卡挂 `QGraphicsDropShadowEffect`
   三级阴影，几何与 α 均为原型 CSS 值 1:1（亮色卡片影为家族中性色
   α7% 发丝影，暗色逐家族加深）。
2. **真分段控件**：工具行「下载中|已完成」选中段 accent 实底 +
   accent_text 字色，hover 有 accent_hover 反馈。
3. **空态升级**：下载页空态卡内 accent-soft 圆角图标盘（Lucide
   download 线性图标）+ accent 实底「新建下载」引导按钮；回收站空态
   同款图标盘（无引导动作）；云盘空态升级为大空卡 + 图标盘 + 主按钮。
4. **语义色**：`success`/`warn`/`danger` 三组语义 token（danger 亮
   `#b91c1c`/暗 `#f87171` = 原型 `--err`）；表格状态列按状态着色
   （theme 切换经 `TaskTableWidget::event(StyleChange)` 重涂），网格卡
   状态行走 QSS `taskStatus` 属性选择器。空态截图无任务行，状态色请在
   有任务时观察（`theme_manager_test` 有映射断言）。
5. **hover 补齐**：`#taskCard`/`#summaryCard` hover 实底
   （`{{card_hover}}` = 原型 `--card-hover`，不再依赖 overlay 近似），
   数据表行 hover 全表通用（`QTableWidget/View::item:hover`）。
6. **排版层级**：基准 13px 密度（原型 body）、页头 18px/700、统计
   22px/700 display 档、节标题 14px/700——整体字级与原型逐档对齐。

## 方法

与 `ui-rd-002` 完全一致：

- Xvfb `:95`，屏幕 1400×900×24（无窗口管理器）
- 真实二进制 `build-desktop/bin/falcon-desktop`
- 每次启动前用隔离的临时 `XDG_CONFIG_HOME` 预置 `FalconTeam/Falcon.conf`：
  `[desktop] theme_family=<warm|cold|graphite>` + `theme_mode=<light|dark>`
- `xdotool search --onlyvisible --pid` 取 WIDTH≥1000 的主窗口，
  `sleep 2` 后 `import -window` 截图

## 像素自检（2026-12-05 二次收口重摄）

对每张截图侧栏区（x 0–60，y 100–700 采样）取**众数色**（6 色量化直方
图计数第一），与 `apps/desktop/src/utils/theme_tokens.hpp` 的 `window`
token（= 原型 `--window` 精确值）对照：

| 组合 | 实测众数色 | token 期望（原型 --window） | 结果 |
|------|-----------|---------------------------|------|
| warm/light | `#f6f4f1` | `0xf6,0xf4,0xf1` | 命中 |
| warm/dark | `#16120f` | `0x16,0x12,0x0f` | 命中 |
| cold/light | `#f4f6f8` | `0xf4,0xf6,0xf8` | 命中 |
| cold/dark | `#131519` | `0x13,0x15,0x19` | 命中 |
| graphite/light | `#f4f7f5` | `0xf4,0xf7,0xf5` | 命中 |
| graphite/dark | `#0f1214` | `0x0f,0x12,0x14` | 命中 |

六张全部精确命中对应 (family, mode) 的窗口底色 token。warm/light 从
一稿的 `#f7f5f2`（手调值）变为原型精确 `#f6f4f1`，即 token 逐值搬运
落屏的直接证据。无跨家族串色。

## 测试

`falcon_desktop_theme_tests`（15 用例全绿）关键断言：

- `ShadowTokensVaryByModeAndFamily`：海拔三档 token = 原型 α/色（暗卡影
  逐家族 89/102/115、弹层 153；亮卡影 18、弹层 46/46/51）
- `ElevationRecolorsOnThemeSwitch`：`apply()`/`sync_all()` 几何与换色
  契约（卡 3/1、悬浮 24/60、弹层 12/40）
- `PrototypeTokensCarriedIntoHeader`：card_hover/track 逐家族值、logo
  六块恒定 `#ffa07a`、info 亮暗值、`--err` 修值、`--border` 角色拆分、
  warm 亮色 window/text/input_bg/card_border 原型精确值
- `TypographyScaleMatchesPrototype`：type/spacing 六档+按钮 padding 值，
  渲染 QSS 含 13/22/18px 与 `padding: 7px 14px`、无残留占位符、无
  28px 旧档

另：`falcon_desktop_page_tests` 43/43、`cloud_page_tests` 3/3、
`device_tests` 22/22（后两者本批补齐缺失的 `elevation.cpp` 链接源，
此前二进制为旧代码陈旧产物）。

## 已知边界（如实记录）

- QSS 无 `box-shadow`/`transition`/`backdrop-filter`：阴影走
  QGraphicsDropShadowEffect（本批已对齐原型值）；过渡动画与背景模糊
  为 QSS 能力外，未伪造。
- 弹层影（`--shadow-pop`）已落悬浮速度窗；QMenu/QComboBox 弹出层仍走
  系统原生窗口阴影（Qt 顶层弹出窗无 CSD 包裹路径）。
- `--accent-ring` 已入 token（α0.28/0.34），QSS 无焦点环能力，暂以
  `:focus` 描边 accent 表达；token 供未来特效消费。
