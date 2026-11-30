# UI-RD-002 C 证据：三家族 × 亮暗主题截图

本目录为 todo `UI-RD-002`（桌面 UI 精修 + 三主题落地）子任务 C 的验收证据：
真实 `falcon-desktop` 二进制在三家族（Warm Console II / Cold Utility II /
Graphite Emerald）× 亮暗两模式下启动的窗口截图，共 6 张。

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

全部 1200×800（主窗口 `resize(1200, 800)`，见 `main_window.cpp`）。
本批摄于 2026-12-01（含 redesign 页面与 action_card 内容自适应修复后的
二进制）。

## 方法

### 环境

- Xvfb `:95`，屏幕 1400×900×24（无窗口管理器）
- 真实二进制 `build-desktop/bin/falcon-desktop`
- `xdotool` 定位窗口 + ImageMagick `import` 截图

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

### 截图脚本要点

```bash
CONF=$(mktemp -d); mkdir -p "$CONF/FalconTeam"
printf '[desktop]\ntheme_family=%s\ntheme_mode=%s\n' "$family" "$mode" \
    > "$CONF/FalconTeam/Falcon.conf"
XDG_CONFIG_HOME="$CONF" ./build-desktop/bin/falcon-desktop &
APP=$!
# 等待主窗口：取该进程下 WIDTH>=1000 的可见窗口（排除托盘窗口）
for id in $(xdotool search --onlyvisible --pid "$APP"); do
    W=$(xdotool getwindowgeometry --shell "$id" | sed -n 's/^WIDTH=//p')
    [ "$W" -ge 1000 ] && MAIN=$id && break
done
sleep 2
import -window "$MAIN" "theme_${family}_${mode}.png"
```

## 像素自检（2026-12-01 本批）

对每张截图侧栏区（x 0–60，y 100–700 采样）取主导色，与
`apps/desktop/src/utils/theme_tokens.hpp` 的 `window` token 逐一对照：

| 组合 | 实测主导色 | token 期望 | 结果 |
|------|-----------|-----------|------|
| warm/light | `#f7f5f2` | `0xf7,0xf5,0xf2` | 命中 |
| warm/dark | `#16120f` | `0x16,0x12,0x0f` | 命中 |
| cold/light | `#f4f6f8` | `0xf4,0xf6,0xf8` | 命中 |
| cold/dark | `#131519` | `0x13,0x15,0x19` | 命中 |
| graphite/light | `#f4f7f5` | `0xf4,0xf7,0xf5` | 命中 |
| graphite/dark | `#0f1214` | `0x0f,0x12,0x14` | 命中 |

六张全部精确命中对应 (family, mode) 的窗口底色 token，无串色
（Warm 鲑橙 / Cold 蓝 / Graphite 绿 accent 互不残留）。
