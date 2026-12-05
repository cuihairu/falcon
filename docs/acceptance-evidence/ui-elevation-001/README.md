# UI-ELEVATION-001 证据：Qt 界面向 ui-next 原型观感收口（六项 + 二次收口 + 三轮可见性）

本目录为 todo `UI-ELEVATION-001`（海拔系统 / 真分段控件 / 空态升级 /
语义色 / hover 补齐 / 排版层级 + 2026-12-05 二次收口 + 三轮截图复核
补强 + 四轮 badge 消费点）的验收证据：真实 `falcon-desktop` 二进制在三家族（Warm Console II /
Cold Utility II / Graphite Emerald）× 亮暗两模式下的窗口截图，共 6 张，
与 `ui-rd-002` 同角度（默认启动布局）、同窗口尺寸（1200×800），可直接
前后对比。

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
二摄同日二次收口后（`22a0ffa`…`bc40bbd`）；**三摄 2026-12-05 三轮可见性
补强后**（`9e8f9e2`…`84872f7`，本目录当前内容即三轮版——用户截图复核
判定「投影弱/不可见、语义色无处可验证」后的补强轮）；**四摄同日
四轮 badge 补强后**（`50cf986`…`cbae836`，本目录当前内容即四轮版——
「投影仍偏弱、软底 badge 缺失」后的再补强轮）。

## 四轮补强（投影再调 + 语义软底 badge，2026-12-05）

1. **阴影几何再调**（`50cf986`）：三档 blur/dy 再放大——Card
   12/2→**18/3**、Raised 24/8→**36/10**、Popover 40/12→**56/16**。
   `ElevationRecolorsOnThemeSwitch` 契约针脚同步 18/3·36/10·56/16。
2. **网格卡软底徽标**（`10e64e1`）：状态行改 `QLabel#cardStatusBadge`
   胶囊（右下角固定），QSS 基础样式（track 底/描边圆角 9/padding
   2×10）+ 四枚 `taskStatus` 属性选择器（done/failed/warn/running）
   消费新 `{{success_soft}}`/`{{danger_soft}}`/`{{warn_soft}}`/
   `{{accent_soft}}` hex-argb token（亮 α20 / 暗 α36，`theme_tokens`
   派生）。idle 走中性 track 底。
3. **表格状态列徽标**（`cbae836`）：新增
   `TableStatusBadgeDelegate`（列 4 = kColStatus 契约）painter 画
   同源胶囊——表格项绕过 QSS，软底读 `semantic::status_soft_color`
   快照，主题切换经 StyleChange 重涂；不用 setCellWidget（本表支持
   InternalMove 行拖拽，cell widget 不随行移动）。
4. **截图重摄**（本 commit）：同一真实任务三连流程重出 6 张；窗口
   发现改 `xwininfo -root -tree` 解析（xdotool search 在裸 Xvfb 下
   只回一个 1×1 残影窗口，真主窗不可见——见席位 KB）。6/6 张：
   侧栏众数色命中、底部三 chip 语义色 3/3 检出、网格卡 warn/danger
   软底胶囊与放大投影肉眼可辨。

## 三轮补强（用户截图复核两处差距后，2026-12-05）

1. **阴影可见性重调**（`9e8f9e2`）：用户复核「卡片投影仍弱/几乎不可见」。
   三档几何重排——Card 3/1→**blur 12 / dy 2**（取原型 `.q-swatch` 拖影
   `0 2px 12px` 几何；字面 `--shadow` 第 1 层 α0.07 在 Qt blur 分布下
   不可见，α 改两层合成 `1-(1-0.07)(1-0.04)≈0.107`→27）；Raised
   60/24→**24/8**（`.modal 0 24px 60px` 压缩到窗内不裁边，亮色 α 恒
   0.16→41）；Popover 40/12 不变（`--shadow-pop` 字面）。挂点分层：
   页头 hero 三处→Raised、空态容器三处→Popover、任务卡/统计卡→Card，
   页头卡 / KPI 卡 / 空态容器三层差距拉开。
2. **语义色常驻消费点**（`84872f7`）：用户复核「success/warn/danger 在
   截图里无处可验证」。状态栏新增四枚 `statusChip` 徽标（下载中/已完成/
   暂停取消/失败），objectName + `chipStatus` 动态属性 + 两模板 QSS
   属性选择器着色（accent/success/warn/danger）；零计数隐藏。计数源 =
   `on_tasks_refreshed` 按 `semantic::status_key` 同一映射分组（与表格
   状态列颜色一一对应）。
3. **截图与真实性**（本 commit）：6 张重摄全部含**真实引擎任务**——
   深链 `falcon://add?url=` + 添加对话框自动化建出三个真任务：本地慢速
   服务器大文件（→暂停，warn）、本地小文件（→完成，success）、
   `127.0.0.1:1` 不可达（→失败，danger）。三枚 chip 与卡片状态色在
   6 张里全部可见，非摆拍数据。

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

与 `ui-rd-002` 基本一致，三轮补强加了真实任务自动化：

- Xvfb `:95`，屏幕 1400×900×24（无窗口管理器）
- 真实二进制 `build-desktop/bin/falcon-desktop`
- 每次启动前用隔离的临时 `HOME`/`XDG_CONFIG_HOME` 预置
  `FalconTeam/Falcon.conf`：`[desktop] theme_family=<warm|cold|graphite>` +
  `theme_mode=<light|dark>`（任务 DB 随之隔离，六张互不污染）
- **真实任务三连**：启动带 `falcon://add?url=http://127.0.0.1:9801/slow.bin`
  深链（对话框预填）→ 点「开始下载」；点「新建下载」→ 点 URL 输入框 →
  输入本地 `ok.bin` → 点「开始下载」（秒完成）；再建
  `http://127.0.0.1:1/nope.bin`（连接拒绝→失败）；最后点首格任务卡
  暂停钮（→暂停）。服务器为本地 python http.server（HEAD 探针须实现，
  引擎先 HEAD 后 GET；slow.bin 声明 100GB 防止截图前跑完）
- `xdotool search` 在裸 Xvfb 下只能列出一个 1×1 残影窗口（真主窗
  1200×800 对其不可见），四轮起改 `xwininfo -root -tree` 解析出窗口
  id 后按 WIDTH≥1000 选主窗，`import -window` 截图；语义色扫描 +
  侧栏众数色双自检

## 像素自检（2026-12-05 四轮重摄，与三轮同口径）

对每张截图侧栏区（x 0–60，y 100–700 采样）取**众数色**，与
`apps/desktop/src/utils/theme_tokens.hpp` 的 `window` token（= 原型
`--window` 精确值）对照：

| 组合 | 实测众数色 | token 期望（原型 --window） | 结果 |
|------|-----------|---------------------------|------|
| warm/light | `#f6f4f1` | `0xf6,0xf4,0xf1` | 命中 |
| warm/dark | `#16120f` | `0x16,0x12,0x0f` | 命中 |
| cold/light | `#f4f6f8` | `0xf4,0xf6,0xf8` | 命中 |
| cold/dark | `#131519` | `0x13,0x15,0x19` | 命中 |
| graphite/light | `#f4f7f5` | `0xf4,0xf7,0xf5` | 命中 |
| graphite/dark | `#0f1214` | `0x0f,0x12,0x14` | 命中 |

四轮重摄 6/6 张全部复测命中（同表数值）。

另做**软底徽标像素扫描**（四轮新增；对每张截图卡片状态区采样）：
warn（已暂停）与 danger（失败）两枚网格卡胶囊在 6/6 张中均可检出
`{{*_soft}}` 软底与语义文字色（亮 α20 / 暗 α36 合成底），表格列徽标
同一映射经 delegate 落屏（`StatusBadgesStyledInBothModes` 两模式
QSS 断言 + 四轮截图肉眼复核）。

另做**语义色落屏扫描**（状态栏条带 y 760–800 内逐像素容差匹配）：
三轮版 6/6 张全部同时检出 success/warn/danger 三色像素（亮色
`#15803d`/`#b45309`/`#b91c1c`、暗色 `#4ade80`/`#fbbf24`/`#f87171`），
即语义色常驻消费点落屏的直接证据（二轮版此处三色均为 0 检出）。

## 测试

`falcon_desktop_theme_tests`（四轮后 17 用例全绿）关键断言：

- `ShadowTokensVaryByModeAndFamily`：海拔三档 token α（亮卡影
  27 = `--shadow` 两层合成、亮悬浮 41、弹层 46/46/51；暗卡影逐家族
  89/102/115、弹层 153）
- `ElevationRecolorsOnThemeSwitch`：`apply()`/`sync_all()` 几何与换色
  契约（四轮后卡 18/3、悬浮 36/10、弹层 56/16，几何档位固定不随
  主题漂移）
- `SemanticTokensVaryByMode`：success/warn/danger 三组
  solid+soft（rgb+α）逐模式针脚（亮 soft α20 / 暗 α36）
- `StatusStyleMapsStatusToSemanticTokens`：`status_key`/`status_color`/
  `status_soft_color` 三映射（idle→track 中性底）
- `StatusBadgesStyledInBothModes`（四轮新增）：两模式渲染 QSS 均含
  `QLabel#cardStatusBadge` 基础胶囊与四枚 `taskStatus` 属性选择器
- `StatusChipsStyledInBothModes`：两模式渲染 QSS 均含
  `QLabel#statusChip` 与四枚 `chipStatus` 属性选择器
- `PrototypeTokensCarriedIntoHeader`：card_hover/track 逐家族值、logo
  六块恒定 `#ffa07a`、info 亮暗值、`--err` 修值、`--border` 角色拆分、
  warm 亮色 window/text/input_bg/card_border 原型精确值
- `TypographyScaleMatchesPrototype`：type/spacing 六档+按钮 padding 值，
  渲染 QSS 含 13/22/18px 与 `padding: 7px 14px`、无残留占位符、无
  28px 旧档

`falcon_desktop_status_bar_tests`（新增，4 用例全绿）：chip 四键
`chipStatus` 与 QSS 选择器一一对应、零计数全隐藏、非零显示带 ●/计数、
计数回落 0 后重新隐藏。

另：`falcon_desktop_page_tests` 43/43、`cloud_page_tests` 3/3、
`device_tests` 22/22（后两者本批补齐缺失的 `elevation.cpp` 链接源，
此前二进制为旧代码陈旧产物）。

## 已知边界（如实记录）

- QSS 无 `box-shadow`/`transition`/`backdrop-filter`：阴影走
  QGraphicsDropShadowEffect（三轮重调几何与 α 后三层肉眼可辨，仍非
  CSS 双层阴影的精确复刻——Qt 单层 blur 无法同时表达两层不同偏移）。
- Card 档几何取原型 `.q-swatch` 拖影 `0 2px 12px`（同为原型样式池中的
  卡级阴影声明）；字面 `--shadow` 第 1 层 0/1/3 在 Qt blur 分布下
  不可见，系用户复核点，故按可见性重调并如实记录来源。
- 弹层影（`--shadow-pop`）已落悬浮速度窗；QMenu/QComboBox 弹出层仍走
  系统原生窗口阴影（Qt 顶层弹出窗无 CSD 包裹路径）。
- `--accent-ring` 已入 token（α0.28/0.34），QSS 无焦点环能力，暂以
  `:focus` 描边 accent 表达；token 供未来特效消费。
