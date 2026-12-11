# 桌面端下载后端：进程内引擎 vs 纯 daemon 客户端

本文评估「`falcon-desktop` 是否应放弃进程内引擎、改为纯粹的 daemon 客户端」。
结论先行：**当前不切换**，但把切换所需的前置条件写清楚，并用测量数据决定何时重新评估。
本文是评估记录，不是已生效决策；生效前请先升级为 `decisions.md` 中的 ADR。

## 1. 现状

桌面端已经有一层后端抽象 `IDownloadBackend`（`apps/desktop/src/services/download_backend.hpp`），
两个实现并存：

| 实现 | 引擎位置 | 需要 daemon | 说明 |
|------|----------|-------------|------|
| `InProcessBackend` | 桌面进程内 | 否 | 直接构造 `falcon::DownloadEngine`，注册内置协议后本地调度 |
| `DaemonRpcBackend` | `falcon-daemon` | 是 | JSON-RPC + WebSocket 事件流，任务台账由 daemon SQLite 落库 |

`falcon-desktop` 的实际链接集（`apps/desktop/CMakeLists.txt`）：

```text
Falcon::core  Falcon::protocols  Falcon::storage  Falcon::drives
falcon_daemon_rpc_client  falcon_task_files
Qt6::Core Gui Widgets Svg Multimedia Network Concurrent
```

实测（Debug，`build-verify`，Qt6）：

- `falcon-desktop.exe` 9.5 MB；
- 直接依赖 DLL 含 `torrent-rasterbar.dll`、`libssh2.dll`、`libcurl-d.dll`、`libcrypto-3-x64.dll`、
  `smb2.dll`、`libexpatd.dll`、`spdlogd.dll`、`fmtd.dll` 与 6 个 Qt6 DLL；
- `libs/protocols/plugins`（ftp/bt/sftp/webdav）与 `libs/storage` 全部进入桌面产物，
  即使当前会话一次 BitTorrent 下载都没有。

## 2. 两条路线的取舍

### 2.1 方案 A：纯客户端（去掉进程内引擎）

| 维度 | 影响 |
|------|------|
| 打包体积 | 可去掉 libtorrent / libssh2 / libmetalink+expat（protocols 链）；若同时把 StorageService 交给 daemon，还能去掉 smb2 |
| 依赖一致性 | 桌面不再需要与 daemon 保持引擎 ABI 兼容，升级节奏解耦 |
| 调度一致性 | 只有一个调度中心，「桌面开着时下载在跑、关掉还在跑」与 CLI/daemon 行为统一 |
| 功能代价 | 离线单机场景必须由桌面拉起本地 daemon 子进程；首次启动时延 + 失败面（端口占用、崩溃、升级中） |
| 开发代价 | 本地调试桌面功能需要一个 daemon 在跑；UI 冒烟要走完整 RPC 链 |
| 现有语义差 | `InProcessBackend` 已经为兼容 daemon 语义打了补丁（例如把 `TaskManager` 的 60s 终态清理周期设成极大值），说明两套引擎的语义已经在分叉 |

### 2.2 方案 B：保留双后端（现状）

- 优点：离线可用、桌面开箱即用、无跨进程故障面。
- 缺点：两套引擎语义要长期对齐；重依赖全部进桌面；打包脚本与 CI 的 Qt job 要承担全量协议依赖。

## 3. 判断

短期内**保留双后端**，理由是当前缺三样关键输入：

1. **桌面真实使用数据**：有多少会话只用进程内后端、有多少连 daemon；
2. **打包体积的目标线**：安装包/便携包的目标大小与 Qt 之外的可裁剪清单；
3. **daemon 生命周期方案**：桌面要不要负责拉起/守护 daemon 子进程、升级时如何不停机。

在三项都没有之前切换到纯客户端，风险是把「开箱即用」换成「必须先有一个健康的后台进程」。

## 4. 如果将来切换，怎么做

分三段，每段都能单独回滚：

1. **收紧边界（现在就可做）**：
   - 桌面 UI/服务层只依赖 `IDownloadBackend`；`falcon/download_engine.hpp` 目前只出现在
     `download_backend.cpp`，要守住这条线（加一条 include 守卫或 CI 检查）；
   - `InProcessBackend` 需要的引擎语义（清理周期、内置协议注册、并发数）收进一个工厂函数，
     避免再次出现「UI 层知道引擎细节」。
2. **默认改走 daemon，进程内后端降级为编译开关**（`FALCON_DESKTOP_INPROCESS_ENGINE=OFF` 默认关）：
   - 桌面启动时探测 daemon，不可用时按配置自动拉起或提示；
   - 保留开关让离线场景与本地调试仍可用。
3. **裁剪链接集**：确认 `StorageService` 与网盘识别是否也能走 daemon RPC，再决定是否把
   `Falcon::storage` / `Falcon::drives` 移出桌面链接集。

验收标准（切换前必须写成测试）：

- 冷启动到可提交任务的耗时 ≤ 现状 + 1.5s（含拉起 daemon）；
- daemon 崩溃/重启时桌面不丢任务、能自愈并给出可见提示；
- 安装包体积下降 ≥ 30%，且 Qt job 不再链接 libtorrent/libssh2；
- 桌面端 39 项 backend 测试在 `DaemonRpcBackend` 单实现下全绿。

## 5. 未决问题

- 桌面是否需要「无 daemon 的离线模式」作为产品卖点？如果需要，方案 A 必须保留编译开关。
- daemon 与桌面同版本发布，但用户可能同时装 CLI：谁负责升级 daemon、旧 daemon 如何被新桌面拒绝？
- 便携版（免安装）怎么处理 daemon 的配置目录与 pid 文件？
