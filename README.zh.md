<div align="center">

  <img src="./assets/falcon.png" alt="Falcon Logo" width="64" height="64"/>

  # Falcon

<p align="center"><a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-blue.svg" alt="License"></a> <a href="https://cuihairu.github.io/falcon/"><img src="https://img.shields.io/badge/docs-online-blue" alt="Docs"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml/badge.svg" alt="Build Status"></a> <a href="https://codecov.io/gh/cuihairu/falcon"><img src="https://codecov.io/gh/cuihairu/falcon/branch/main/graph/badge.svg" alt="codecov"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml/badge.svg" alt="Nightly"></a> <a href="https://github.com/cuihairu/falcon"><img src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg" alt="Platform"></a> <a href="https://isocpp.org/"><img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg" alt="C++17"></a> <a href="https://doc.qt.io/"><img src="https://img.shields.io/badge/Qt-6.2%2B-41CD52.svg" alt="Qt 6.2+"></a> <a href="https://github.com/cuihairu/falcon/releases"><img src="https://img.shields.io/badge/status-in%20development-orange.svg" alt="状态：开发中"></a></p>

  **统一资源传输引擎（Universal Resource Transfer Engine）**

  跨平台的 C++ 传输引擎,统一承载 HTTP、FTP、SFTP、WebDAV、对象存储与
  P2P 资源的下载与访问,以 CLI、Daemon、桌面端多形态交付。传输底座基于
  开源组件:libcurl、OpenSSL、libtorrent、libssh2 承载各协议数据面;
  下载统一使用单一 V1 引擎(libcurl 路径),无引擎版本开关,aria2 兼容
  参数/RPC 参照 aria2 的语义实现。

  [English](README.md) | [中文](README.zh.md)
</div>

## 文档与设计

- [文档站](https://cuihairu.github.io/falcon/zh/) · [English docs](https://cuihairu.github.io/falcon/)
- 仓库维护说明：[简体中文](docs/zh/README.md) · [English](docs/README.md)
- [交互原型](docs/design/ui-next/index.html) · [原型说明](docs/design/ui-next/README.zh.md)
- [贡献指南](CONTRIBUTING_CN.md) · [许可证](LICENSE)

## 界面

桌面端当前设计是 ui-next 交互原型：暖橙为默认主题色，冷蓝 / 石墨绿可切换，
支持亮色 / 深色 / 跟随系统；表格 / 卡片双任务视图。以下为原型导出的设计图：

<p align="center">
  <img src="docs/public/design/ui-next/screens/warm-dark/023-download-table.png" alt="下载视图 · 表格（暖橙暗色）" width="49%"/>
  <img src="docs/public/design/ui-next/screens/warm-light/001-download-table.png" alt="下载视图 · 表格（暖橙亮色）" width="49%"/>
</p>

完整图库（25 屏 × 三主题色 × 亮暗，共 150 张）见
[`docs/public/design/ui-next/screens/`](docs/public/design/ui-next/screens/) 与
[文档站](https://cuihairu.github.io/falcon/zh/)；设计说明与评审记录见
[docs/design/ui-next/README.zh.md](docs/design/ui-next/README.zh.md)。

## 特性

- **单一 V1 下载引擎**
  - 基于 libcurl,多线程分段下载、断点续传、全局/任务级限速、重试、任务超时清理、
    覆盖保护与临时文件原子发布;无引擎版本开关,所有传输统一走 libcurl 数据面
- **多协议支持**,围绕单一传输核心分级组织:

  | 层级 | 协议 | 定位 |
  |------|------|------|
  | **1 · 核心传输**(默认开) | HTTP/HTTPS、FTP/FTPS、SFTP、WebDAV | 文件传输:断点续传、分段下载、限速、代理 |
  | **2 · P2P 与多源**(默认开) | BitTorrent/Magnet、Metalink | 分片级 P2P(libtorrent)、镜像列表整文件哈希校验;多源分段传输(P2SP)当前未启用 |
  | **3 · 链接兼容**（迅雷/QQ 旋风/快车默认开） | 迅雷（`thunder://`）、QQ 旋风、快车、ED2K、HLS/DASH | 迅雷/QQ 旋风/快车：包装链接解码后委托共用入口（迅雷下载已在 CLI/daemon/桌面三入口验收；QQ 旋风/快车经共用入口对本地源逐字节验收）；ED2K 已通过 aMule 互通验收，默认关闭。HLS/DASH 下载待实现 |
  | **资源访问**(默认开) | S3、OSS、COS、Kodo、又拍云 | 对象存储(SigV4)、远程浏览、资源搜索 |
- **Metalink**:RFC 5854 `.meta4` / Metalink3 `.metalink` 镜像列表,发布前整文件哈希校验;
  多源分段下载当前未启用
- **守护进程与 RPC 服务** (`falcon-daemon`):aria2 兼容 JSON-RPC,同端口 HTTP +
  WebSocket(可直接对接 AriaNg),实时事件流(下载开始/暂停/完成/出错/进度),
  SQLite 任务持久化与重启恢复,`daemon.json` 配置与 SIGHUP 热重载,
  MCP 工具端点(`/mcp`,供 AI 助手调用)
- **P2SP 网络** (`falcon-swarmd`):独立部署的会合服务(节点发现:Ed25519 挑战认证、
  Bearer + 限频、群组令牌、黑名单),daemon `p2sp.share` 把开启共享的下载向会合服务
  公告并按 TTL 续期、完成后撤销;内置只读数据服务(`GET /by-sha256/<hex>`,支持
  Range)供对端拉取已校验文件;swarm 源的可发现/公告(按 NAT 标记过滤、整文件哈希校验,
  查询面在共享关闭时同样可用;多源镜像拉取当前未启用);RPC `falcon.swarm.status`/`falcon.swarm.setShare`,
  CLI `--swarm-server` 单发公告;默认关闭
- **桌面应用** (Qt6):Fluent 设计语言、亮暗主题、无边框窗口、表格/网格双任务视图、
  云盘浏览、资源搜索、双后端(进程内引擎或 Daemon RPC + WebSocket 事件刷新)
- **命令行工具** (`falcon-cli`):60+ 个 aria2 兼容参数、批量输入文件、JSON 配置
- **浏览器扩展** (Chromium + Firefox,MV3):下载接管、右键菜单下载、页面链接批量收集,
  以及**媒体嗅探**——按 tab 检测视频/音频/HLS `.m3u8`/DASH `.mpd` 请求,可选包含
  `ts`/`m4s` 分片,一键发送到桌面应用或 daemon。接管默认保守:仅拦截安全白名单内
  的真实下载类型(zip/exe/mp4/pdf 等)且超过 1MB 大小下限,页面小图/脚本不受影响
  (`*` 通配恢复全接管);见
  [`apps/browser_extension/`](apps/browser_extension/README.md)
- **性能相关设计**:
  - 多连接分段下载,自适应分段
  - 基于 libcurl 的多线程数据面与事件通知机制
  - 连接复用降低延迟
  - 速度控制与带宽限制(全局/任务级)
- **高级特性**:
  - 文件哈希校验(MD5/SHA1/SHA256/SHA512)
  - 断点续传,中断自动恢复
  - 多镜像故障切换
  - HTTP 代理(明文与 CONNECT 隧道)与 SOCKS5
- **云存储集成**:
  - 亚马逊 S3、阿里云 OSS、腾讯云 COS、七牛云 Kodo、又拍云
  - 自定义 endpoint,支持 MinIO / RustFS / 私有化网关（AWS SigV4 请求签名）
- **远程资源浏览**: 浏览 FTP/S3/OSS/COS/Kodo/又拍云/WebDAV/SMB/SFTP 目录
- **资源搜索**: 内置搜索提供者框架,支持种子和文件资源搜索
- **设备配对与传输**: 桌面端/守护进程实例用一次性配对码配对,配对设备台账带
  在线/离线状态,任务列表可直接把已下载文件发送到在线设备(桌面端有传输进度行)。
  过渡期传输走 daemon RPC 链路(帧泵,已端到端验收);NAT 直连打洞传输开发中
  (候选交换 + 加密直连待接通)。
- **安全配置**: AES-256-GCM 加密存储凭据,主密码保护

## 快速开始

### 一键安装（每日构建）

一条命令从每日构建安装桌面版（匿名下载，幂等——重跑即升级）：

```bash
# Linux / macOS
curl -fsSL https://raw.githubusercontent.com/cuihairu/falcon/main/scripts/install.sh | bash
```

```powershell
# Windows（PowerShell 5.1+）
irm https://raw.githubusercontent.com/cuihairu/falcon/main/scripts/install.ps1 | iex
```

| 平台 | 产物 | 说明 |
|------|------|------|
| Linux x86_64 | `falcon-desktop-nightly-x86_64.AppImage` | 装到 `~/.local/bin/falcon-desktop` |
| Linux ARM64 | `falcon-desktop-nightly-aarch64.AppImage` | 装到 `~/.local/bin/falcon-desktop` |
| macOS Apple Silicon | `falcon-desktop-macos-arm64-nightly.dmg` | 装到 `/Applications`；ad-hoc 签名未公证，首次打开请右键 →「打开」 |
| Windows x64 | `falcon-desktop-setup-nightly.exe` | Inno Setup 安装器，静默装到 `Program Files`；用户 PATH（注册表）+ 开始菜单快捷方式；旧版 `%LOCALAPPDATA%\Falcon` zip 布局自动清理 |
| macOS Intel | — | 暂未构建，请用下方源码构建 |

### 浏览器扩展（Chromium：Chrome / Edge / Brave）

每日构建同时附带 MV3 浏览器扩展（`falcon-nightly-extension.zip`，一份包
通吃所有 Chromium 内核浏览器——Chrome / Edge / Brave 同 manifest 同构建）
见 [Releases](https://github.com/cuihairu/falcon/releases) 页面。Firefox 内核
不同，单独出包（见下节）。浏览器无法直接安装 zip，请先解压：

1. 下载并解压压缩包到一个目录（解压后不要删除该目录）。
2. 打开 `chrome://extensions`（Edge：`edge://extensions`）。
3. 开启**开发者模式**，点击**加载已解压的扩展程序**。
4. 选择解压出的目录——其根目录下直接含有 `manifest.json`。

### 浏览器扩展（Firefox）

每日构建另附 `falcon-nightly-extension-firefox.zip`（Firefox 115+），与
Chromium 包同源构建，manifest 打了 Firefox 变体补丁（event page
background scripts + gecko id）。Firefox 侧仅支持临时加载：

1. 下载并解压压缩包到一个目录（解压后不要删除该目录）。
2. 打开 `about:debugging#/runtime/this-firefox`。
3. 点击**临时载入附加组件…**（Load Temporary Add-on…），选择解压目录
   里的 `manifest.json`。
4. Firefox 重启后临时加载会消失，按同样方式重新加载。（永久安装需要在
   addons.mozilla.org 上架，见路线图。）

若从源码构建，可直接加载 `apps/browser_extension/` 目录。

### OpenWrt / iStoreOS（ipk + LuCI）

每日构建附带全静态 musl ipk 包（`falcon_*_x86_64.ipk`、`falcon_*_aarch64.ipk`、
`luci-app-falcon_*_all.ipk`、`app-meta-falcon_*_all.ipk`、`SHA256SUMS`），
提供 daemon（aria2 兼容 JSON-RPC）、procd init 与 LuCI 传输面板：

```bash
# 在路由器上（先校验 SHA256SUMS，再装三个包）
opkg install falcon_*_x86_64.ipk luci-app-falcon_*_all.ipk app-meta-falcon_*_all.ipk
```

1. 启用并启动：LuCI「服务 → Falcon」里勾选启用（或 `uci set falcon.falcon.enabled=1 && uci commit falcon`），
   然后 `/etc/init.d/falcon start`。procd init 每次启动时从 UCI 渲染
   `/var/etc/falcon-daemon.json`。
2. 传输面板：「服务 → Falcon」展示服务状态、活动传输（aria2 `tellActive`）、
   全局统计与最近日志；经 daemon JSON-RPC 可添加/暂停/继续/删除任务。
3. `/etc/config/falcon` 与 `/etc/init.d/falcon` 是 conffile——升级保留你的修改。
   RPC 默认监听 `127.0.0.1:6800`（设 `falcon.falcon.rpc_listen_host` 可对局域网开放）。
4. `app-meta-falcon` 携带 iStore 应用元数据（图标 + 清单），用于 iStore 应用商店展示。

### 源码构建

```bash
# 克隆仓库
git clone https://github.com/cuihairu/falcon.git
cd falcon

# 从源码编译
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

CI 全部 nightly 构建产物附在
[Releases](https://github.com/cuihairu/falcon/releases) 页面（滚动 `nightly` 标签）。

### 基本使用

```bash
# 简单下载
falcon-cli https://example.com/file.zip

# 多线程下载（5个连接）
falcon-cli -x 5 https://example.com/large_file.iso

# 限速下载（1MB/s）
falcon-cli --max-download-limit=1M https://example.com/video.mp4

# 断点续传默认启用，也可用 aria2 风格显式开关
falcon-cli --continue true https://example.com/partial.zip

# 从文件批量下载
falcon-cli -i urls.txt -j 3

# 通过代理并附加请求头
falcon-cli --proxy http://127.0.0.1:7890 \
  -H "Authorization: Bearer TOKEN" \
  https://example.com/file.bin

```

### aria2 兼容参数

```bash
# 连接设置
falcon-cli -x 16 -s 16 --min-split-size=1M https://example.com/file.zip
# -x: 单任务最大连接数
# -s: -x 的别名（aria2 --split，同一任务连接数）

# 重试设置
falcon-cli -r 5 --retry-wait 10 https://example.com/file.zip

# 超时设置
falcon-cli --timeout 30 https://example.com/file.zip

# HTTP 认证
falcon-cli --http-user=user --http-passwd=pass https://example.com/file.zip

# 自定义 User-Agent
falcon-cli --user-agent="Falcon/1.0" https://example.com/file.zip

# 输出目录与文件名
falcon-cli -d /tmp/downloads -o custom_name.zip https://example.com/file.zip
```

完整参数列表见 `falcon-cli --help`。

## 支持的协议

| 协议 | 状态 | 描述 |
|------|------|------|
| HTTP/HTTPS | 已启用 | 标准 Web 协议，支持断点续传 |
| FTP/FTPS | 已启用 | 文件传输协议，支持被动模式 |
| Metalink | 已启用 | RFC 5854 `.meta4` / Metalink3 `.metalink` 镜像列表，整文件哈希校验 |
| SFTP | 已启用 | libssh2 数据面，known_hosts 校验 + 断点续传 |
| WebDAV | 已启用 | `dav://` / `davs://`，libcurl 数据面，Basic/Digest 认证 + 断点续传 |
| BitTorrent | 已启用 | libtorrent 数据面（缺库时回落内置纯 C++ 模式） |
| 迅雷 | 默认启用 | 经典 `thunder://` 链接（Base64 `AA..ZZ`）：解析后委托共用下载入口，下载已在 CLI、daemon、桌面三入口验收（签名 URL 参数逐字节穿透）；真实链接的客户端指纹后缀仍会被严格 Base64 解码拒收 |
| QQ 旋风 | 默认启用 | 包装链接接入共用入口：含显式原站 URL 的 GID 形态可本地下载，仅离线 GID 的链接显式报解析服务不可用；经共用入口对本地源逐字节验收 |
| 快车 | 默认启用 | `flashget://`/`fg://` 接入共用入口（成对 `[FLASHGET]` 标记剥除、query 参数逐字节保留）；经共用入口对本地源逐字节验收 |
| 电驴 | 可选插件 | peer 与查源下载、校验、续传已通过 aMule 互通验收，默认构建关闭 |
| HLS/DASH | 可选插件 | 已有 M3U8 解析与链接识别，实际媒体下载未实现，默认关闭 |

## 云存储支持

仓库已实现库层级的云存储浏览（`libs/storage`），覆盖亚马逊 S3、阿里云
OSS、腾讯云 COS、七牛云 Kodo、又拍云：列举、树形视图、对象信息、建目录/改名/
递归删除、配额查询、对象上传，并支持自定义 endpoint（MinIO / RustFS / 私有化网关），对要求
鉴权的 S3 兼容服务自动进行 AWS Signature V4 请求签名。此外支持 WebDAV/SMB/SFTP
远程目录浏览（NAS 场景）。桌面应用的云盘页
面即基于这些模块构建。

> **注意**：CLI 目前未提供存储浏览命令。部分旧示例中出现的 `--list`、`--tree`、
> `--search`、`--add-config`、`--set-master-password` 等参数**并未实现**——请使用
> 桌面应用，或直接调用相关库。

## 安全配置

`libfalcon-drives` 提供加密配置管理器（SQLite 存储，AES-256-GCM 凭据加密，主密码
保护）。桌面应用的设置页基于它实现。CLI 管理命令尚未开放。实现以运行时插件形式分发
（`plugins/drives/config_storage`），`falcon_drives` 门面本身不链接任何第三方库。

## 高级功能

### 资源搜索
`libfalcon-drives` 内置搜索提供者框架（`resource_search`）：提供者接口、URL 校验、
磁力链接解析、过滤/排序/截断，以及通用爬虫搜索提供者。CLI 搜索命令尚未实现，集成
请参见库 API。

### 远程目录浏览
`libfalcon-storage` 实现 `ResourceBrowser` 接口，覆盖 FTP、S3、OSS、COS、
Kodo、又拍云与 WebDAV——格式化树/表格列举、路径校验、递归操作。桌面云盘页面即基于它构建。

### MCP 工具服务
daemon 在 `POST /mcp` 暴露 MCP（Model Context Protocol）端点（Streamable HTTP，
与 RPC 同端口）。Claude Desktop、Cursor 等 AI 宿主可以列出并调用 13 个工具——
10 个下载工具（`falcon_add_download`、`falcon_list_tasks`、`falcon_get_task`、暂停/恢复/移除、
全局暂停/恢复、全局统计、任务文件清单）+ 全局选项与做种工具——用自然语言说「把这个链接下下来」「下到
哪一步了」即可驱动下载。以 `--enable-mcp` 或 `daemon.json` 的
`"mcp": {"enabled": true}` 开启；鉴权复用 `rpc.secret`（`Authorization: Bearer`，
未配置 secret 时端点拒绝一切请求）。宿主侧配置（Streamable HTTP）：

```json
{
  "mcpServers": {
    "falcon": {
      "url": "http://127.0.0.1:6800/mcp",
      "headers": { "Authorization": "Bearer <你的 rpc.secret>" }
    }
  }
}
```

阶段 2 已落地（stdio 薄壳 `falcon-mcp`、`GET /mcp` SSE 进度订阅、全局选项
与做种工具）；完整契约见 [docs/developer/mcp-server.md](docs/developer/mcp-server.md)。

## 架构设计

Falcon 采用模块化架构，下载统一使用单一 V1 引擎：

```mermaid
graph TD
    APP["<b>应用层</b><br/>falcon-cli · falcon-daemon · desktop (Qt6)"]
    CORE["<b>Falcon 核心库</b><br/>V1 DownloadEngine · TaskManager<br/>ProtocolRegistry · EventDispatcher"]
    PROTO["<b>libfalcon-protocols</b><br/>HTTP · FTP · BitTorrent · Metalink · HLS · 私有协议"]
    STOR["<b>libfalcon-storage</b><br/>S3 · OSS · COS · Kodo · 又拍云资源浏览"]
    DRV["<b>libfalcon-drives</b><br/>网盘 · 资源搜索 · 加密配置"]
    INFRA["<b>基础设施</b><br/>libcurl · OpenSSL · libtorrent · spdlog · SQLite · nlohmann/json"]

    APP --> CORE
    PROTO --> CORE
    STOR --> CORE
    DRV --> CORE
    CORE --> INFRA
```

### 引擎与事件模型

Falcon 使用单一 V1 下载引擎，围绕 `DownloadEngine`、`TaskManager` 与 `ProtocolRegistry` 构建：

1. **任务执行**：`TaskManager` 排队任务并经协议处理器执行
2. **协议路由**：`ProtocolRegistry` 将 URL 分派给对应处理器
3. **分段传输**：基于 libcurl 的 HTTP/FTP 处理器执行多线程分段下载与断点续传
4. **事件上报**：`EventDispatcher` 向监听器派发状态、进度与完成回调

## 开发指南

### 系统要求
- CMake 3.15+
- C++17 兼容的编译器（推荐 GCC 11+ / Clang 14+ / MSVC 2019+）
- libcurl 7.68+
- OpenSSL 1.1.1+
- nlohmann/json 3.10+
- spdlog 1.9+
- SQLite 3.35+
- libtorrent-rasterbar 2.0+（可选，BitTorrent 插件）
- Qt 6（可选，桌面应用）

### 编译选项
```bash
# 启用/禁用组件与协议插件
cmake -B build -S . \
  -DFALCON_BUILD_CLI=ON \
  -DFALCON_BUILD_DAEMON=ON \
  -DFALCON_BUILD_DESKTOP=ON \
  -DFALCON_ENABLE_HTTP=ON \
  -DFALCON_ENABLE_FTP=ON \
  -DFALCON_ENABLE_METALINK=ON \
  -DFALCON_ENABLE_BITTORRENT=ON \
  -DFALCON_ENABLE_SFTP=ON \
  -DFALCON_ENABLE_WEBDAV=ON \
  -DFALCON_ENABLE_THUNDER=ON \
  -DFALCON_ENABLE_QQDL=ON \
  -DFALCON_ENABLE_FLASHGET=ON \
  -DFALCON_ENABLE_ED2K=ON \
  -DFALCON_ENABLE_HLS=ON \
  -DFALCON_ENABLE_CLOUD_STORAGE=ON \
  -DFALCON_ENABLE_RESOURCE_BROWSER=ON \
  -DFALCON_ENABLE_RESOURCE_SEARCH=ON \
  -DFALCON_ENABLE_CONFIG_MANAGER=ON
```

HTTP、FTP、BitTorrent、SFTP、WebDAV、Metalink、云存储、资源浏览/搜索、
配置管理器与包装链接插件（迅雷/QQ 旋风/快车）默认开启——包装链接解
码后委托共用入口（迅雷下载在 CLI/daemon/桌面三入口通过验收；QQ 旋风/
快车经共用入口对本地源逐字节验收）；ED2K 与实验性的 HLS/DASH 插件默认关闭。ED2K 已通过 aMule 互通验收。

## 贡献指南

我们欢迎贡献！请查看我们的[贡献指南](CONTRIBUTING_CN.md)了解详情。

### 代码风格
- 遵循 Google C++ 风格指南
- 使用 `clang-format` 进行代码格式化
- 为新功能编写单元测试

## 许可证

本项目采用 Apache License 2.0 许可证 - 详见 [LICENSE](LICENSE) 文件。

## 致谢

- [libcurl](https://curl.se/) 用于 HTTP/FTP/SFTP 支持
- [libtorrent](https://www.libtorrent.org/) 用于 BitTorrent 支持
- [nlohmann/json](https://github.com/nlohmann/json) 用于 JSON 处理
- [spdlog](https://github.com/gabime/spdlog) 用于日志
- [OpenSSL](https://www.openssl.org/) 用于加密操作
- [SQLite](https://sqlite.org/) 用于任务持久化与配置存储
- [Qt 6](https://www.qt.io/) 用于桌面应用

## 功能路线图

### 已完成
- [x] 单一 V1 下载引擎（libcurl 数据面）
- [x] HTTP/HTTPS、FTP/FTPS 插件
- [x] Metalink 下载（镜像列表 + 整文件哈希校验；多源分段拉取当前未启用）
- [x] 命令行工具（60+ aria2 兼容参数）
- [x] Daemon：aria2 兼容 JSON-RPC（HTTP + WebSocket 事件流）、SQLite 持久化、SIGHUP 热重载、MCP 工具端点（13 工具）
- [x] P2SP 阶段 1+2：falcon-swarmd 会合服务，daemon 公告/撤销 + TTL 续期，RPC falcon.swarm.status/setShare，CLI --swarm-server，内置 /by-sha256 数据服务，swarm 源的可发现/公告（NAT 过滤 + 哈希校验；多源镜像拉取当前未启用）
- [x] 桌面应用（Qt6，Fluent 设计、亮暗主题、云盘浏览）
- [x] 迅雷经典链接：解析 + 委托下载经共用入口在 CLI/daemon/桌面三入口验收
- [x] 包装链接下载（QQ 旋风、快车）：经共用入口对本地源逐字节验收
- [x] ED2K 下载：启用可选插件后已通过 aMule 互通验收
- [x] SFTP、WebDAV 协议（libssh2 / libcurl 数据面）
- [x] 云存储浏览（S3、阿里云OSS、腾讯云COS、七牛云、又拍云）
- [x] 资源搜索、加密配置管理
- [x] 浏览器扩展 (Chromium + Firefox,MV3):下载接管、媒体嗅探(视频/音频/HLS/DASH)、页面链接批量收集、popup 任务面板

### 进行中
- [ ] 更多私有协议与网盘直链解析

### 计划中
- [ ] 更多私有协议与网盘直链解析增强
- [ ] 移动端支持

---

<div align="center">
  Falcon Team
</div>
