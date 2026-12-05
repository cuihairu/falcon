# Falcon 项目当前状态（README_CURRENT）

> 本文件是**给协作者看的现状快照**：按「已实现 / 已端到端验收 / 已随包发布」三档
> 记录每项能力的实际证据。面向用户的介绍请看 `README.md`（英）与 `README.zh.md`（中）；
> 进度明细与逐项验收记录看 `todo.md`（每行带 commit hash + 证据）。
>
> 最后核对：2026-12-05。测试数与 CI 描述以当日实测为准。

## 一句话现状

四大形态（CLI / Daemon / 桌面端 / swarmd）全部在开发中且每日构建出包；
HTTP/FTP/BT/迅雷系包装链接的下载闭环已端到端验收，ED2K/HLS 已过解析关
但下载路径未验收；云存储浏览与跨设备传输已落地可演示，跨 NAT 真机链路待验收。

## 能力状态表（三档口径）

三档含义：
- **已实现**：代码在主干，有单测覆盖；
- **已端到端验收**：todo.md 有对应条目勾选，证据是本地回环测试或真实服务走查；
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
| ED2K（电驴） | ✅ 解析对齐 ED2K-001 | ❌ 下载路径未验收（ED2K-002..008 未做） | ✅ 插件随包 |
| HLS/DASH | ✅ 解析 | ❌ 下载路径未验收 | ✅ 插件随包 |
| 网盘直链解析（百度/夸克等） | ❌ | ❌ | ❌ 待用户点名目标网盘 |
| 云存储浏览（S3/OSS/COS/Kodo/Upyun + WebDAV/SMB/SFTP） | ✅ | ✅ 含上传 | ✅ |
| 桌面端（Qt6，任务列表/托盘/主题/云盘页/资源搜索） | ✅ | ✅ 离屏截图沙盒走查 | ✅ |
| Daemon（aria2 兼容 JSON-RPC，26 方法 + WebSocket 事件流） | ✅ | ✅ SQLite 持久化 + 重启恢复 | ✅ |
| CLI（aria2 风格参数） | ✅ | ✅ | ✅ |
| 跨设备：配对码 + 设备台账 + RPC 帧泵传输 | ✅ | ✅ DDC-004/005/UI-D2D-001（f7cccd6） | ✅ |
| 跨设备：NAT 打洞直连 | ✅ 模块级 DDC-002（9c83107） | ❌ 候选交换 + DTLS（DDC-002b/003）未接通 | ❌ |
| 跨设备：跨 NAT 真机验收 | — | ❌ DDC-006 待真机窗口 | ❌ |
| swarmd（P2SP 会合服务，阶段 0） | ✅ loopback e2e | ✅ 四测试 target | ❌ 未进包 |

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
- drives 云盘插件随 AppImage 载荷打包（todo APPIMG-PLUGINS-001）。

## 构建与测试基线

- C++17 / CMake 3.15+ / ninja；依赖经 vcpkg manifest 或系统库。
- 2026-12-05 实测：桌面全量配置注册 **2953** 项测试，shared 精简配置 **2735** 项；
  protocols 系 488/488 本地全绿（2.07s 量级套件跑批）。
- CI（`.github/workflows/cmake-multi-platform.yml`）：Ubuntu/Windows 双平台 +
  macOS；桌面 CI 腿 `FALCON_BUILD_UI_SANDBOX=ON` 把离屏截图沙盒一并编译
  （Windows 腿暂 OFF，待 MSVC 探针）。
- 警戒线惯例：全绿先核对测试数，防「只验了编译」。

## 架构分层（未变）

```text
falcon_core        # 核心领域模型、任务调度、事件、协议抽象、引擎门面
falcon_protocols   # 具体协议插件、分段下载、网络 I/O
falcon_storage     # 资源浏览、对象存储浏览器
falcon_drives      # 网盘、分享链、资源搜索、配置管理
```

依赖方向单向：`protocols/storage/drives → core`，core 不反向依赖。
内建协议注册经弱符号桩解耦（`libs/core/src/builtin_protocol_handlers_stub.cpp`）：
最终程序链接 `falcon_protocols` 后真实注册函数接管。

版本号现状：**来源分裂**——`libs/core/include/falcon/version.hpp`（0.1.0，
core/desktop「关于」/daemon RPC getVersion 用）vs `apps/cli`、`apps/daemon` 的
`project(VERSION)`（0.2.0，CLI 横幅/默认 UA/MCP serverInfo/OpenWrt ipk 用），
nightly 产物两个面各报各的（详表见 `docs/developer/release.md`）；统一属版本号
决策，待用户拍板。仓库内无 CPack；打包全部在 GitHub Actions（nightly-build.yml）。

## 当前开放工作（指向 todo.md，不在此复制）

按 todo.md 的 P0/P1 排序执行，逐项一条 commit + 勾行带证据。当前主要缺口：

1. ED2K / HLS 下载路径验收（解析已过，数据面未过）；
2. 跨设备直连链路：候选交换通道 + DTLS 加密直连（DDC-002b/003），
   然后跨 NAT 真机验收（DDC-006，需远端真机窗口）;
3. Windows 桌面 CI 腿的 MSVC UI 沙盒探针；
4. 网盘直链解析：等用户点名目标网盘与接入方式。

---

*核对记录：2026-12-05 DOC-STATUS-001 全面刷新（此前版本停在 2026-07-16，
完成度百分比表述已废弃，改用上面的三档口径）。*
