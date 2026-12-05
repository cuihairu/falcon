# UI-RD-002 C 证据：三家族 × 亮暗主题截图

本目录为 todo `UI-RD-002`（桌面 UI 精修 + 三主题落地）子任务 C 的验收证据：
真实 `falcon-desktop` 二进制在三家族（Warm Console II / Cold Utility II /
Graphite Emerald）× 亮暗两模式下启动的窗口截图（6 张），外加一张设置页
运行中切换家族的实证截图（1 张）。

> **视觉类条目待用户亲验**：本目录只提供截图与像素自检记录，不做任何
> 「视觉通过」结论；`todo.md` 中 C 项的勾选由用户完成。

## 截图清单

| 文件 | 家族 | 模式 |
|------|------|------|
| `theme_warm_light.png` | Warm Console II | 亮色 |
| `theme_warm_dark.png` | Warm Console II | 深色 |
| `theme_cold_light.png` | Cold Utility II | 亮色 |
| `theme_cold_dark.png` | Cold Utility II | 深色 |
| `theme_graphite_light.png` | Graphite Emerald | 亮色 |
| `theme_graphite_dark.png` | Graphite Emerald | 深色 |
| `theme_family_switch_live.png` | 运行中 warm→cold 实证（设置页） | 亮色 |

前六张全部 1200×800（主窗口 `resize(1200, 800)`，见 `main_window.cpp`）。

**本批摄于 2026-12-06**，对应包含 UI-ELEVATION-001 全部四轮精修
（海拔阴影 / 13px 排版 / 语义徽标 / 软底胶囊）后的二进制
（`build-desktop` 构建于 2026-12-05 21:36，晚于最后一个 QSS 触点提交）。
2026-12-01 旧批截图早于 ELEVATION 批次，已整体替换——warm 亮色窗口
token 在 ELEVATION 二稿由 `#f7f5f2` 修为原型精确值 `#f6f4f1`，旧图
不再代表当前界面。

## 方法

### 环境

- Xvfb `:97`，屏幕 1400×900×24（无窗口管理器、无合成器）
- 真实二进制 `build-desktop/bin/falcon-desktop`
- `xwininfo -root -tree` 定位窗口（xdotool search 在裸 Xvfb 下只见
  1×1 残影）+ ImageMagick `import` 截图

### 启动态注入

主题由 QSettings 读取（`main_window.cpp` 构造器）：org `FalconTeam`，
app `Falcon`，`desktop` 组键 `theme_family`（`warm|cold|graphite`）与
`theme_mode`（`light|dark`）。为忠实还原每种组合的启动态，每次启动前用
隔离的临时 `XDG_CONFIG_HOME` 预置 `FalconTeam/Falcon.conf`：

```ini
[desktop]
theme_family=<warm|cold|graphite>
theme_mode=<light|dark>
```

### 运行中家族切换实证（`theme_family_switch_live.png`）

A4 的 GUI 行为面（设置页下拉选择即热生效）走查：

1. warm/light 启动 → 点击侧栏「偏好设置」；
2. 点击「主题」家族下拉（QComboBox 弹开；裸 Xvfb 无合成器，半透明
   弹层渲染为黑块——**Xvfb 观测限制**，真机桌面有合成器不受此影响，
   故用键盘 ↓+Enter 选择而非坐标点击；
3. 选「Cold Utility II」→ 立即生效：下拉显示 Cold Utility II，全窗
   accent 鲑橙→蓝、checkbox SVG 同步换族、窗口/卡片底变冷灰；
4. 截图 + 双重校验：QSettings 落盘 `theme_family=cold`；侧栏主导色
   变为 cold/light 窗口 token `#f4f6f8`（30,342 px 精确命中）。

## 像素自检（2026-12-06 本批）

对每张截图侧栏区（x 0–60，y 100–700 采样）做**精确色直方图**，主导色
必须与 `apps/desktop/src/utils/theme_tokens.hpp` 的 `window` token
精确相等（期望值由脚本从该头文件解析，不手抄）；并扫描其余两家族
（同模式）窗口 token 占比 >5% 视为串色。**判等必须用精确色**：5-bit
量化桶会把 `#f6f4f1`/`#f4f7f5`/`#f7f7f7` 撞进同一桶（30,30,30），
无法区分命中与串色（2026-12-01 旧批用量化主导色，分辨力不足）。

| 组合 | 实测主导色 | token 期望 | 结果 |
|------|-----------|-----------|------|
| warm/light | `#f6f4f1` | `0xf6,0xf4,0xf1` | 命中（30,676 px） |
| warm/dark | `#16120f` | `0x16,0x12,0x0f` | 命中 |
| cold/light | `#f4f6f8` | `0xf4,0xf6,0xf8` | 命中（30,676 px） |
| cold/dark | `#131519` | `0x13,0x15,0x19` | 命中 |
| graphite/light | `#f4f7f5` | `0xf4,0xf7,0xf5` | 命中（30,676 px） |
| graphite/dark | `#0f1214` | `0x0f,0x12,0x14` | 命中 |

六张全部精确命中对应 (family, mode) 的窗口底色 token，无串色
（Warm 鲑橙 / Cold 蓝 / Graphite 绿 accent 互不残留）；三张亮色图
主导色 px 数完全一致（30,676）且各家族次级色（hover/选中底）计数
一致、色相随族——家族管线在三族间均匀施加。
