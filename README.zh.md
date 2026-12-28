<div align="center">

  <img src="./assets/falcon.png" alt="Falcon Logo" width="64" height="64"/>

  # Falcon

<p align="center"><a href="LICENSE"><img src="https://img.shields.io/badge/license-Apache%202.0-blue.svg" alt="License"></a> <a href="https://cuihairu.github.io/falcon/"><img src="https://img.shields.io/badge/docs-online-blue" alt="Docs"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/cmake-multi-platform.yml/badge.svg" alt="Build Status"></a> <a href="https://codecov.io/gh/cuihairu/falcon"><img src="https://codecov.io/gh/cuihairu/falcon/branch/main/graph/badge.svg" alt="codecov"></a> <a href="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml"><img src="https://github.com/cuihairu/falcon/actions/workflows/nightly-build.yml/badge.svg" alt="Nightly"></a> <a href="https://github.com/cuihairu/falcon"><img src="https://img.shields.io/badge/platform-Linux%20%7C%20macOS%20%7C%20Windows-lightgrey.svg" alt="Platform"></a> <a href="https://isocpp.org/"><img src="https://img.shields.io/badge/C%2B%2B-17-00599C.svg" alt="C++17"></a> <a href="https://doc.qt.io/"><img src="https://img.shields.io/badge/Qt-6.2%2B-41CD52.svg" alt="Qt 6.2+"></a> <a href="https://github.com/cuihairu/falcon/releases"><img src="https://img.shields.io/badge/status-in%20development-orange.svg" alt="状态：开发中"></a></p>

</div>

Falcon 是一套用 C++17 实现的跨平台下载引擎。你可以用桌面应用管理本机下载，用 CLI 执行脚本，或在 NAS 上运行 Daemon。三种入口共用可嵌入的 C++ 下载库，普通下载无需注册账号。

[English](README.md) · [用户指南](https://cuihairu.github.io/falcon/zh/) · [当前能力](README_CURRENT.md) · [架构与愿景](docs/design/architecture.zh.md) · [待办](todo.md) · [已完成记录](features.md)

## 选择入口

| 目标 | 从这里开始 |
|---|---|
| 管理本地和远端任务 | [Qt 桌面端](apps/desktop/README.md) · [浏览器扩展](apps/browser_extension/README.md) |
| 脚本或批量下载 | [CLI 用法](docs/zh/guide/usage.md) · [构建指南](BUILD.md) |
| 部署后台服务 | [NAS / Docker](apps/daemon/docker/README.md) · [原生 JSON-RPC](docs/design/rpc-contracts.md) · [MCP](docs/zh/developer/mcp-server.md) |
| 嵌入其他 C++ 项目 | [下载库接入](docs/design/download-libraries.zh.md) · [独立消费工程](libs/download/tests/consumer/) |
| 需要设备互联、会合或账号服务 | [Connects](libs/connects/) · [Swarm](apps/swarmd/docker/README.md) · [账号服务](apps/accountd/docker/README.md) |

## 当前能力与方向

下载引擎支持 HTTP/HTTPS 分段与续传，并可按构建配置加入 FTP、SFTP、WebDAV、BitTorrent、Metalink 等协议。ED2K、HLS/DASH 在根构建中默认关闭。桌面端和 Daemon 还可组合资源浏览、搜索、设备协作与自托管 P2SP。实际可用范围取决于依赖、插件和目标端配置。

**演进方向**是让 Falcon 自己与第三方应用使用相同的公共接口。当前先处理状态一致性和恢复，再完善[模块化 SDK](docs/design/sdk-platform.zh.md)。移动端绑定与后台执行、[媒体按需读取](docs/design/media-streaming.zh.md)、[开发者工具加速](docs/design/developer-acceleration.zh.md)和托管私有网络均属规划。现有 HLS/DASH 下载与播放器 SDK 分别验收。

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
提供 daemon（Falcon 原生 JSON-RPC）、procd init 与 LuCI 传输面板：

```bash
# 在路由器上（先校验 SHA256SUMS，再装三个包）
opkg install falcon_*_x86_64.ipk luci-app-falcon_*_all.ipk app-meta-falcon_*_all.ipk
```

1. 启用并启动：LuCI「服务 → Falcon」里勾选启用（或 `uci set falcon.falcon.enabled=1 && uci commit falcon`），
   然后 `/etc/init.d/falcon start`。procd init 每次启动时从 UCI 渲染
   `/var/etc/falcon-daemon.json`。
2. 传输面板：「服务 → Falcon」展示服务状态、活动传输（`falcon.task.active`）、
   全局统计与最近日志；经 daemon JSON-RPC 可添加/暂停/继续/删除任务。
3. `/etc/config/falcon` 与 `/etc/init.d/falcon` 是 conffile——升级保留你的修改。
   RPC 默认监听 `127.0.0.1:6800`（设 `falcon.falcon.rpc_listen_host` 可对局域网开放）。
4. `app-meta-falcon` 携带 iStore 应用元数据（图标 + 清单），用于 iStore 应用商店展示。

### 源码构建与 CLI

安装[构建依赖](BUILD.md)后，在仓库根目录执行以下命令。单配置生成器的可执行文件位于 `build/bin`，多配置生成器通常还需进入 `Release`。以下用法假设已将可执行文件目录加入 PATH。

```sh
cmake -S . -B build -DFALCON_BUILD_DESKTOP=OFF -DFALCON_BUILD_TESTS=OFF
cmake --build build --config Release --target falcon-cli
```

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

## C++ SDK

```cmake
find_package(FalconDownload CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Falcon::download)
```

```cpp
#include <falcon/download.hpp>

auto engine = falcon::create_download_engine();
```

上例针对独立安装的下载包。整体安装使用 `find_package(Falcon CONFIG REQUIRED)`。完整示例见[任务创建和结果检查](libs/download/tests/consumer/main.cpp)。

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
