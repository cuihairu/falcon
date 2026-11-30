# 原生桌面界面审计（2026-12-01，UI-AUDIT P2）

「原生桌面界面按 impeccable 流程补审」：层级 / 排版 / 对比度 a11y / 布局 /
边界态。截图在 `screenshots/<family>_<mode>/<surface>.png`（6 主题组合 ×
7 面：下载中 / 已完成 / 资源发现 / 云盘空间 / 回收站 / 偏好设置 / 添加下载
对话框；warm light 另附网格视图与浮窗特写）。方法：真实二进制
（`build-desktop/bin/falcon-desktop`）离屏捕获——Xvfb :97 1280×900，
QSettings 预设家族/模式，xdotool 点击侧栏导航行（每面独立进程），
`import -window` 截图；空数据态（无任务）即为边界态基线。

## 1. 对比度 a11y（WCAG 2.x，程序化计算）

色值唯一事实源 `apps/desktop/src/utils/theme_tokens.hpp`；脚本按家族×主题
解析 token 表并计算文本对比比。阈值：正文/次级/输入/悬停底文字 ≥4.5:1；
强调色/分隔线等 UI 组件 ≥3:1；分隔线与禁用文字为装饰性/豁免信息。

| 组合 | text/window | text/card | 次/window | 次/card | accent/window | accent_text/accent | text/input_bg |
|------|-------------|-----------|-----------|---------|---------------|--------------------|---------------|
| Warm light | 14.49 | 15.76 | 7.68 | 8.36 | 4.76 | 5.18 | 12.67 |
| Cold light | 14.29 | 15.48 | 5.39 | 5.84 | 4.50 | 4.88 | 12.56 |
| Graphite light | 14.90 | 16.07 | 6.06 | 6.54 | 4.76 | 5.13 | 13.02 |
| Warm dark | 16.73 | 15.15 | 8.92 | 8.07 | 9.37 | 8.87 | 13.38 |
| Cold dark | 17.03 | 15.56 | 6.92 | 6.32 | 6.60 | 6.32 | 14.15 |
| Graphite dark | 16.65 | 15.37 | 7.43 | 6.86 | 9.78 | 8.91 | 14.08 |

**0 失败**。Cold 亮色 text/页底 5.39:1、accent/页底 4.50:1 是六组中最低但仍过线。

### 已知弱项（如实记录）

- **危险色 token（`danger`）六套统一 `#c42b1c`**：dark 三族下 danger/window
  = 3.23~3.32（接近 3:1 线的 UI 组件标准），danger/card 未单独定义（card
  在 dark 三族与 window 同值）。危险色仅出现在关闭窗口按钮 hover 底 +
  x-on-light.svg 图标（图标非文本，3:1 线）。
- **禁用文字（`text_disabled`）六组 2.15~3.62**：WCAG 豁免禁用控件文字，
  但与相邻 enabled 文字对比差 <2:1 的三组（Cold light 2.15 / Warm light
  2.29）——视觉上 disabled 与 enabled 区分度弱，属可接受但非最优。
- 边框/分隔线（`divider`/`card_border`）亮色 1.17~1.20:1、dark 1.34~1.48:1：
  装饰性，不承载信息（状态靠左侧 3px accent 条 + 底色 + 图标区分）。

## 2. 资源与占位符纪律

- QSS 模板（fluent_light/dark.qss）**零硬编码 hex**——全部 23 个占位符走
  `render_qss()` token 填充；占位符清单与 `theme_manager.cpp` 替换表逐项
  对齐（已核对）。
- QSS `url()` 引用的 1 个图标（x-on-light.svg）存在于 qrc（41 图标全核对）。
- token 表按家族×主题 6 套独立取值，家族切换无共享缓存串味（见
  ThemeManagerTest，commit 9952397）。

## 3. 层级 / 排版 / 布局 / 边界态

方法：真实二进制（`build-desktop/bin/falcon-desktop`）离屏捕获，Xvfb :97
1280×900，QSettings 预设家族/模式，xdotool 点击侧栏导航行（坐标取自应用内
`FALCON_NAV_DUMP=1` 延时打印的按钮中心，取 polish 后值），`import -window`
截图；每面独立进程，空数据态即为边界态基线。6 组合 × 7 面（下载中/已完成/
资源发现/云盘空间/回收站/偏好设置/添加下载对话框）共 42 张，逐面 md5 核验互异
（见 `screenshots/`）。

- **页面层级一致**：顶栏（logo + 搜索 + 设置/通知/新建）→ 侧栏分组导航（我的
  下载 / 发现与空间 / 跨设备与节点 / 账号与分享，分节小标题 + 1px 分隔线）→
  内容区（页标题 16px 粗体 + 副标题 13px 次级色 + 主体）。六组合结构一致，无
   token 差异导致的错位/截断。
- **排版对比清晰**：标题（16px 600）/ 副标题（13px `text_secondary`）/ 正文
  13px / 控件标签 13px，靠字重 + 字号 + 色三层拉开层级；空态标题 16px +
  正文 13px + 内联链接（accent）。无裸文字堆叠。
- **边界态**：6 个数据页空态均为「插画 + 标题 + 副标题（含内联链接）」三段式
  （如「暂无下载任务 / 复制链接或点击『新建以下载』开始下载」「暂无已完成任
  务」），无空白屏、无裸列表、无异常报错；添加对话框为标题 + 副标题 + URL
  输入（占位提示）+ 主按钮「开始下载」，居中卡片 620px。
- **布局**：侧栏固定 232px，内容区留白一致（卡片 16/18px margins，卡间距
  16px）；主题卡片内三列（家族/模式下拉 + 右侧当前态标签）+ 说明文字换行自
  然；侧栏选中项左侧 3px accent 条 + 底色 + 图标三重区分。

## 4. 坏损修复清单

- **[已修] 悬浮速度窗忽略主题家族**：`setup_speed_float()` 只调
  `apply_theme(current_theme())`，未在创建后补 `apply_family(family())`；而
  `set_family()` 在 MainWindow 构造期（`main_window.cpp:167`）早于
  `setup_speed_float()`（`main_window_runtime.cpp:175`）发射 `family_changed`，
  浮窗错过信号，`family_` 恒为默认 Warm。症状：冷灰两族下浮窗仍显暖橙——
  实证：修复前三族浮窗截图字节完全相同（warm/cold/graphite light 均
  9c7eb…）。修法：`setup_speed_float()` 内 `apply_theme` 后补
  `apply_family(theme_manager_->family())`；修复后三族浮窗渲染互异
  （warm 9c7eb / cold 1277e / graphite 77b77）。回归测试
  `ThemeManagerTest.LateWidgetReadsCurrentFamily`（钉住「初始化须显式喂当前
  家族」不变量）。证据：`docs/review/screenshots/warm_light/`（主窗）与修复
  说明。
- **[核实非缺陷] 设置页主题卡片文字颜色**：低分辨率拼图下「当前生效：浅色
  （…）」疑似误用危险红 `#c42b1c`；全分辨率逐像素扫描主题卡片区域
  （x560–1160, y200–380）橙/红像素数为 **0**，文字为常规 `text` 色，仅侧栏
  选中项与导航图标为暖橙 accent。无红字误用（此前目视为降采样伪影）。

## 复现方法（截图）

```bash
Xvfb :97 -screen 0 1280x900x24 &
DISPLAY=:97 XDG_CONFIG_HOME=<conf: theme_family/theme_mode> \
  build-desktop/bin/falcon-desktop &
# 侧栏导航行中心坐标由 FALCON_NAV_DUMP=1 应用内打印（polish 后值）
xdotool mousemove --window <MAIN> 116 <nav_y>; xdotool click 1
import -window <TGT> out.png   # TGT: 对话框开时为最大非主窗口，否则主窗
```
