# Qt 界面 ↔ ui-next 原型逐屏核对

> **2026-12-31 更新**　查看[64 项逐屏截图复核](qt-visual-audit.zh.md)。以下保留历史实现记录，其中的勾选和对齐数量仅表示当时的实现判断。当前视觉验收仍有 5 个高优先级问题。

2026-12-30 复核 · 核对范围：原型 44 屏（选屏器全量）× `apps/desktop` 当前实现
状态图例：✅ 对齐 · ⚠ 部分对齐（有差异）· ❌ 缺失 · 🔵 有意不做（已文档化）

> **2026-12-23 实现轮**：首轮核对的 P0 全部、P1 大部、P2 文案已在 Qt 落地并编译
> 通过（`falcon-desktop` Release）。下文状态已按落地后实况更新；实现轮的遗留
> 子项汇总在文末「遗留清单」。

## 历史实现总览

- 44 屏中：✅ 35 · ⚠ 7 · ❌ 0 · 🔵 2（mcp-activity、AI 任务标记有意不做）；`UI-UX-004`、`UI-UX-006`～`UI-UX-010` 已落地，剩余差异为实机/视觉验收项
- `UI-UX-006` 视觉规范离屏审计覆盖 7 主题家族 × 明暗 14 组合的 WCAG 对比度、QSS token/焦点规则、主控件 32px 点击区与 100/125/150/200% 缩放（7/7 通过）；手工截图对照与用户视觉签收仍归 `UI-RD-002`
- 首轮 4 处骨架级不一致（导航分组、顶栏入口、「此电脑」路由、我的资源页）**已全部落地**
- Qt 独有多出：局域网资源页、DispatchTaskDialog、FilePreviewWidget、设置诊断卡

## P0 · 骨架（首轮 4 项，已全部落地）

| # | 原型决策 | 落地情况 |
|---|---|---|
| 1 | 「我的下载」组含**我的资源** | ✅ `MyLibraryPage`（route `my-library`）：分类 chips（全部/片库/软件库/音乐/资料/图片）+ 搜索 + 播放 + 星标（与我的收藏共用 `favorites/paths`） |
| 2 | 「账号与社交」组顺序 | ✅ 账号 → 主页 → 关注 → 收藏 → 消息 → 好友；关注/收藏已移出「发现与空间」 |
| 3 | 顶栏文件夹图标 | ✅ 插件市场按钮前，`libraryClicked` → `open_workspace_page("my-library")` |
| 4 | 「此电脑」双击打开我的资源 | ✅ `shell\open\command` 带 `--page my-library`；`falcon-page:` 深链通道（单实例转发 + 主实例路由） |

## 逐屏对应表

### 我的下载

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 1 | 下载中 · 卡片 | `DownloadPage` 网格视图 | ✅ | 卡片 meta 行内联连接来源（`cardConn`，N 连接 · Tracker/Peer/DHT/PEX，仅下载中）；「播放」按钮已加（边下边播） |
| 2 | 下载中 · 列表 | `DownloadPage` 表格视图 | ✅ | 连接来源并入**速度列副行**（`conn_info_text` 与卡片共用）；引擎无「镜像」计数，其位置由 Tracker 承担（已定稿口径） |
| 3 | 任务右键菜单 | `download_page_actions.cpp` | ✅ | 文案已统一为「收藏至我的收藏」 |
| 4 | 文件详情 | `TaskDetailDialog` + `download_dialog_policy` | ✅ | 「连接来源」区块（种子/连接/DHT/Tracker/PEX 分项）；`UI-UX-005` 已区分「未设置校验 / 等待元数据 / 校验中 / 通过 / 失败」，详情头按文件名·状态·速度·剩余排序；Qt 多出文件预览与解压 |
| 5 | 已完成 | `DownloadPage` 完成视图 | ✅ | [无记录时的引导](index.html?screen=completed&empty=1) 为新增设计，待 Qt 核对。 |
| 6 | 我的资源 | `MyLibraryPage` | ✅ | 分类/搜索/播放/星标/打开文件夹全落地 |
| 27 | 已完成右键菜单 | `download_page_actions.cpp` 完成态 | ✅ | 文案已统一 |

### 我的上传 / 我的分享

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 35 | 上传任务 | `UploadPage(false)` + `upload_empty_policy` | ⚠ | `UI-UX-008` 已落地空队列「选择文件做种」（已完成 BT 候选）与「查看上传历史」；引擎无按需启动做种 RPC，不伪造「等待连接」，与原型仍有能力边界差异。 |
| 36 | 上传历史 | `UploadPage(true)` + `upload_empty_policy` | ✅ | 空历史直达「查看上传任务」，停止最后做种任务后可进入（`UI-UX-008`）。 |
| 37 | 分享管理 | `LibraryPage` route | ✅ | |
| 17 | 隔空传送 | `AirdropPage` | ✅ | |
| 18 | 分享组 | `ShareGroupsPage` | ✅ | |
| 19 | 分享记录 | `ShareRecordsPage` | ✅ | |

### 发现与空间

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 7 | 资源搜索（旧 `discovery` 路由） | `DiscoveryPage` | ✅ | Qt 多「做种」排序维度（注释已注明） |
| 7b | 资源嗅探（`sniff` 路由） | `SniffResourcesPage` | ✅ | 「发现与空间」下与资源搜索并列的二级入口 |
| 8 | 云盘空间 | `CloudPage` | ✅ | |
| 39 | 我的关注 | `LibraryPage` route | ✅ | 导航已入「账号与社交」组 |
| 40 | 我的收藏 | `LibraryPage` route | ✅ | 同上；星标与我的资源页共用 `favorites/paths` |
| 41 | 公开目录 catalog | `LibraryPage` route | ✅ | |
| 42 | 资源详情 resource | `LibraryPage` route | ✅ | |

### 设备与节点

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 43 | 附近设备 | `NearbyPage` | ⚠ | 真实发现已上线；缺「小米互传」筛选（实验性插件，远期，可接受） |
| 10 | 跨设备 | `CrossDevicePage` | ✅ | 同步内容含「好友消息」开关（默认关，LocalStore `sync/friend_messages`） |
| 11 | 我的设备 | `NasNodesPage` | ✅ | |
| 29 | NAS Web 管理 | `NasWebPage` + 节点侧 LuCI / daemon Web 控制台 | ⚠ | `UI-UX-010` 已落地：OpenWrt LuCI 11 个 UCI 字段按三组、状态页四卡/筛选/日志筛选/空队列与 RPC 失败重试；daemon Web 控制台对齐 fnOS 下载任务/历史记录/文件浏览/设备配对四屏真实 RPC，并明示 Docker Compose 与 UCI 写入为演示/设备侧能力。真实 OpenWrt 路由器与飞牛 NAS 实机浏览器验收仍待设备环境。 |
| — | （原型无） | `LanResourcesPage` 局域网资源 | — | Qt 独有；原型归属待定 |

### 账号与社交

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 12 | 我的账号 | `AccountPage` | ✅ | |
| 38 | 我的主页 | `LibraryPage` route | ✅ | |
| 13 | 我的好友 | `FriendsPage` | ✅ | |
| 15 | 系统消息 | `MessagesPage` tab0 | ✅ | 原型两屏合并为页内 tab（结构差异可接受） |
| 16 | 好友消息 | `MessagesPage` tab1 | ⚠ | 常驻提醒条（不经过服务器 · 端到端同步）+「管理同步设备」入口已落地；**缺会话头同步摘要（"已同步至 N 台设备"）与登录后同步授权流程**（需传输面支持，遗留） |

### 插件市场与设置

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 14 | 插件市场 | `PluginMarket` | ⚠ | 「已安装」首 tab 已落地（内置能力 + 已加载第三方插件，来源徽标）；启用开关/更新/卸载无引擎接口，仅展示状态；浏览器扩展无 Chromium/Firefox 子页签（合并单卡，可接受） |
| 21 | 偏好设置 | `SettingsPage` | ⚠ | 14 组顺序已对齐原型；逐项见下（代理引擎侧未接，见遗留） |
| 22 | MCP 调用记录 | — | 🔵 | 生产无审计接口，维持有意不做 |

设置页逐项对照。原型的[设置分组](qt-ux-plan.zh.md#ui-ux-004)已将软件更新和关于 Falcon 分开，Qt 仍使用合并入口。

| 原型组 | Qt 对应 | 状态 | 差异 |
|---|---|---|---|
| 外观 | 外观 | ✅ | |
| 常规 | 常规（feature flags） | ✅ | 悬浮窗已拆出为独立组 |
| 悬浮速度窗 | 悬浮速度窗 | ✅ | 三态策略（默认总显示）+ 悬停任务明细 + 贴边自动收起全部落地；旧布尔键自动迁移 |
| 下载 | 下载 + 下载完成后 | ✅ | |
| 播放 | 播放 | ✅ | 播放器选择（系统默认/mpv/PotPlayer/VLC/自定义路径+浏览）+ 边下边播 + 缓冲阈值，自持久化 `playback/*` |
| 上传与做种 | 上传与做种 | ✅ | |
| 网络连接 | 网络连接 | ⚠ | 全局代理 UI + 应用层 `QNetworkProxy` 即时生效（手动未填主机视为不代理）；**引擎侧（HTTP 任务/BT SOCKS5）未接**，LAN 与 daemon RPC 本就不经 Qt 网络栈保持直连 |
| 浏览器与剪贴板 | 浏览器与剪贴板 | ✅ | |
| 资源站 | 资源站 | ✅ | |
| 存储 | 存储（默认下载目录 + 存储节点入口 + 回收站保留期） | ✅ | |
| 通知 | 通知 | ✅ | 错误提醒 + 前台时仅应用内提醒（两层模型互斥规则）落地 |
| 高级 | 高级（诊断卡并入） | ✅ | 诊断子区更名「诊断与崩溃报告」；开关改无文字拨杆、行样式与其它设置卡统一（settingsRowTitle/settingsRowSeparator） |
| AI 与 MCP | AI 与 MCP | ✅ | |
| 软件更新 | 软件更新 | ✅ | `UI-UX-004` 已拆为独立入口：当前版本、检查结果、渠道、自动检查与周期（关闭自动检查后周期禁用、仍可手动检查） |
| 关于 Falcon | 关于 Falcon | ✅ | `UI-UX-004` 已落地：构建日期/提交号注入、平台、核心与 Qt 编译/运行版本、时区与 Apache 2.0 许可，复制前隐私守卫拒绝路径/设备标识/凭据 |

### 系统集成与弹层

| 屏 | 原型 | Qt 实现 | 状态 | 差异 |
|---|---|---|---|---|
| 30 | [Windows 系统托盘](index.html?screen=tray-windows) | `tray_menu.cpp` + `tray_status.cpp` + `tray_badge_policy` | ⚠ | `UI-UX-007` 已落地：32 单位内嵌徽标（中心 22、半径 9、白环 2）与原型配色/字形修复 16/20/24/32 像素裁切，菜单头四态摘要与暂停/继续按真实快照同步。Windows 真任务栏与高分屏目视验收仍归 `UI-RD-002`。 |
| — | [Linux 桌面](linux-desktop.html) | `main_window_runtime.cpp` 关闭事件 + `linux_tray_exit_policy` + `tray_exit_dialog` | ⚠ | `UI-UX-009` 无托盘退出确认已落地：仅配置了「关闭到托盘」且托盘不可用时弹「退出 Falcon？」三选一（取消/最小化/退出），默认取消，最小化保持任务运行，退出才保存设置并接受关闭；8 种桌面（GNOME/KDE/XFCE/MATE/Cinnamon/Plasma/LXQt/Ubuntu）状态图标与菜单实机布局仍依赖 Linux 图形会话验收。 |
| — | [macOS 菜单栏](macos-menubar.html) | 现有 Qt 托盘共用实现 | ⚠ | 原型为单色鹰标，下载进度环保持正圆，暂停与完成用不同角标。速度文字独立排布，待 macOS 实机验证。 |
| 31 | 悬浮窗 · 长方形详情 | `SpeedFloatWidget` 详情形态 | ✅ | 悬停任务明细弹出层（任务名+进度条+速度，最多 5 条 + 溢出计数） |
| 32 | 悬浮窗 · 六边形紧凑 | `SpeedFloatWidget` 紧凑形态 | ✅ | 贴边收缩窄条（18px + 阴影边距，悬停/拖动即展开，右缘保持） |
| 34 | 通知（Toast） | `ToastHost` | ⚠ | 应用内 toast + 两层模型已落地（前台应用内/后台系统通知，完成/失败/做种/解压全走 `notify_user` 裁决）；形态为**底部居中单条**（新消息替换），未做右下角滑入队列/悬停暂停倒计时（简化，可后续补） |
| 23 | 添加下载任务 | `AddDownloadDialog` | ✅ | |
| 24 | 匹配码配对 | `PairCodeDialog` | ✅ | |
| 25 | 展示传送码 | `ShowCodeDialog` | ✅ | |
| 26 | 添加 NAS 节点 | `AddNodeDialog` | ✅ | |
| 27 | 登录 | `LoginDialog` | ✅ | |
| 28 | 编辑资料 | `EditProfileDialog` | ✅ | |
| — | （原型无） | `DispatchTaskDialog`、`ChangeEmailDialog` | — | Qt 独有弹层 |
| 此电脑入口 | 命名空间扩展 → 我的资源 | `file_manager_entry.cpp` | ✅ | `--page my-library` 路由落地 |

## 遗留清单（实现轮之后）

**P1 遗留（需后端/传输面，UI 已就位）**
1. 全局代理的**引擎侧**接线：HTTP 任务经引擎 per-task proxy、BT 须 SOCKS5（应用层 Qt 代理已生效）
2. 好友消息会话头同步摘要（"已同步至 N 台设备"）与登录后授权流程
3. 插件「已安装」的启用开关/更新/卸载动作（引擎无接口，当前仅状态展示）

**P2 文案与小项**
4. 附近设备「小米互传」筛选（实验性插件，远期，可缓）
5. Toast 形态增强：右下角滑入、最多 3 条队列、悬停暂停倒计时（当前单条底部居中）
6. 决定 `LanResourcesPage` 的原型归属（补原型屏 or 并入附近设备）
7. MCP 调用记录、AI 任务标记：维持"有意不做"，文档保持说明

**Qt 超前于原型**（原型可补画）
- 文件详情的文件预览与压缩包解压
- 悬浮窗大小/透明度/鼠标穿透
- 资源搜索「做种」排序维度
- 局域网资源页
