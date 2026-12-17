# Falcon 项目当前状态（README_CURRENT）

> 本文件是给协作者看的产品状态与能力边界摘要。面向用户的介绍请看
> `README.md`（英）与 `README.zh.md`（中）；当前未完成工作只列在 `todo.md`，
> 已完成实现经过保留在 `changelog/`。
>
> 最后核对：2026-12-06。下方构建与测试基线保留对应实测日期。

## 一句话现状

CLI、daemon 和桌面端有常规下载闭环，NAS 与 Relay 有独立镜像构建。
ED2K 完成了与 aMule 的互通验收，作为可选功能默认关闭。HLS/DASH 仍缺实际下载。
设备配对、文件传输和组同步已有实现；公网跨 NAT 验收、账号云端和好友/分享组远端服务仍有明确缺口。

## 能力状态表（三档口径）

三档含义：
- **已实现**：代码在主干，有对应测试或接口覆盖；
- **已端到端验收**：通过本地回环、真实服务或跨设备实测；
- **已随包发布**：出现在 nightly 滚动构建的产物里（见下「包产物」）。

| 能力 | 已实现 | 已端到端验收 | 已随包发布 |
|------|--------|-------------|-----------|
| HTTP/HTTPS 下载（多连接分段、断点续传） | ✅ | ✅ | ✅ |
| FTP/FTPS | ✅ | ✅ | ✅ |
| BitTorrent/Magnet（DHT/PEX） | ✅ | ✅ | ✅ |
| Metalink | ✅ | ✅ | ✅ |
| 迅雷系包装链接（thunder/thunderxl/flashget/qdl） | ✅ | ✅ LINK-001/002/003 | ✅ |
| SFTP（libssh2，known_hosts 验证） | ✅ | ✅ 真实 sshd 走查 2026-10-01 | ✅ |
| WebDAV（浏览 + 经 URL 走 HTTP 数据面） | ✅ | ✅ | ✅ |
| ED2K（电驴） | ✅ peer、服务器/Kad 查源、网页源、校验续传 | ✅ ED2K-008，aMule 互通 | 默认关闭，Nightly 配置未显式启用 |
| HLS/DASH | M3U8 解析与 URL 识别，下载为占位实现 | — | 默认关闭 |
| 网盘直链解析（百度/夸克等） | ❌ | ❌ | ❌ 待用户点名目标网盘 |
| 云存储浏览（S3/OSS/COS/Kodo/Upyun + WebDAV/SMB/SFTP） | ✅ 浏览，S3/WebDAV 支持上传 | ✅ 基础浏览与 S3/WebDAV 上传 | AppImage 运行时插件验收见 APPIMG-PLUGINS-001 |
| 桌面端（Qt6，任务列表/托盘/主题/云盘页/资源搜索） | ✅ | ✅ 离屏构建和页面走查 | ✅ |
| Daemon（Falcon 原生 JSON-RPC、Falcon 扩展与 WebSocket 事件流） | ✅ | ✅ SQLite 持久化 + 重启恢复 | ✅ |
| CLI（aria2 风格参数） | ✅ | ✅ | ✅ |
| 跨设备：配对码 + 设备台账 + RPC 帧泵传输 | ✅ | ✅ DDC-004/005/UI-D2D-001（f7cccd6） | ✅ |
| 跨设备：打洞直连、DTLS 与中继 | ✅ 连接模块与专项工具 | ✅ 局域网跨设备路径；公网跨 NAT 仍待 DDC-006b | 相关会话和组同步按下方边界分项说明 |
| swarmd（P2SP 会合与 Relay） | ✅ | ✅ loopback 与跨设备专项验收 | ❌ 未进包 |

## 包产物（nightly 滚动构建，见 `.github/workflows/nightly-build.yml`）

| 平台 | 产物 | 触发 |
|------|------|------|
| Linux x86_64 | falcon-desktop-nightly-x86_64.AppImage | schedule / workflow_dispatch |
| Linux aarch64 | falcon-desktop-nightly-aarch64.AppImage | 同上 |
| macOS arm64 | falcon-desktop-macos-*.dmg（ad-hoc 签名） | 同上 |
| Windows x64 | falcon-desktop-setup-*.exe（Inno Setup）+ 便携 .zip | 同上 |
| 浏览器扩展 | Chromium .crx + .zip、Firefox .zip | 同上 |
| OpenWrt | ipk 双架构（falcon + luci-app-falcon + app-meta-falcon） | 同上 |
| NAS 镜像 | falcon-daemon-nightly-{amd64,arm64}.tar（docker load） | 同上 |
| 中继镜像 | falcon-relay-nightly-{amd64,arm64}.tar（docker load） | 同上 |
| 校验 | SHA256SUMS | — |

- 全部滚动 `nightly` tag，版本标识 = nightly（display = 日期 + sha）；
- **没有正式版本**：按项目红线，正式 Release 只在用户明确给出版本号后手动触发；
- AppImage 工作流已加入 drives 插件复制和包内 ABI 检查；新双架构 Nightly 产物尚待 CI 生成后验收。

## 构建与测试基线

- C++17 / CMake 3.15+ / ninja；依赖经 vcpkg manifest 或系统库。
- 2026-12-05 实测：桌面全量配置注册 **2953** 项测试，shared 精简配置 **2735** 项；
  protocols 系 488/488 本地全绿（2.07s 量级套件跑批）。
- CI（`.github/workflows/cmake-multi-platform.yml`）：Ubuntu/Windows 双平台 +
  macOS；桌面 CI 腿 `FALCON_BUILD_UI_SANDBOX=ON` 把离屏截图沙盒一并编译
  （Windows 腿暂 OFF，待 MSVC 探针）。
- 警戒线惯例：全绿先核对测试数，防「只验了编译」。

## 架构分层

```text
falcon_core        # 核心领域模型、任务调度、事件、协议抽象、引擎门面
falcon_protocols   # 具体协议插件、分段下载、网络 I/O
falcon_storage     # 资源浏览、对象存储浏览器
falcon_drives      # 网盘、分享链、资源搜索、配置管理
falcon_task_files  # 桌面和 daemon 共用的回收站文件操作
```

依赖方向单向：`protocols/storage/drives → core`，core 不反向依赖。
内置协议注册由应用入口显式调用 `falcon::register_builtin_protocol_handlers()`
（实现在 `falcon_protocols`）完成，core 侧不再保留弱符号桩。

版本号现状：**来源分裂**——`libs/core/include/falcon/version.hpp`（0.1.0，
core/desktop「关于」/daemon RPC getVersion 用）vs `apps/cli`、`apps/daemon` 的
`project(VERSION)`（0.2.0，CLI 横幅/默认 UA/MCP serverInfo/OpenWrt ipk 用），
nightly 产物两个面各报各的（详表见 `docs/developer/release.md`）；统一属版本号
决策，待用户拍板。仓库内无 CPack；打包全部在 GitHub Actions（nightly-build.yml）。

## 当前产品缺口

- **桌面 UI**：`docs/design/ui-next/index.html` 是当前视觉基准。真实界面仍待用户按相同窗口和数据状态验收；顶栏已有分类搜索面板，覆盖下载、当前连接云盘（后台可取消索引最多 32 层、4096 个目录、50000 项，结果最多显示 1000 项）、设备/NAS、收藏、历史和下载链接。索引缓存 5 分钟，应用内文件变更后失效；范围上限或目录读取失败时提示结果可能不完整。
- **账号与分享**：账号会话、资料同步、好友请求和分享组同步尚未接入远端服务；相关页面的本地数据操作不等于云端能力。
- **设备直连**：设备配对、传输和组同步已有实现与专项跨设备验证；公网跨 NAT 验收依赖外部安全组端口，具体条件见 `todo.md` 的 DDC-006b。
- **发布包**：AppImage 插件部署代码已落地，新双架构产物尚待 CI 生成后在干净系统验证；正式 RC 仍须同一提交通过完整跨平台验收。
- **下载协议**：HLS/DASH 还没有真实下载数据面；网盘分享链解析需按目标平台和授权方式另行立项。

具体任务和外部前置条件见 [`todo.md`](todo.md)。长期设计依据见
[`docs/design/device-direct-connection.md`](docs/design/device-direct-connection.md)
与 [`docs/design/ui-next/README.zh.md`](docs/design/ui-next/README.zh.md)。

---

*状态快照核对：2026-12-06。完成度百分比不作为项目进度口径。*
