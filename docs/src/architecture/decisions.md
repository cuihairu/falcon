# 架构决策

本文记录当前代码中已经体现出来、后续开发应继续遵守的架构决策。它不是一次性路线图，而是用于避免文档和实现再次漂移的约束清单。

## ADR-001：核心库不依赖具体协议实现

决策：

`libfalcon-core` 只定义 `IProtocolHandler`、`ProtocolRegistry` 和任务/事件抽象，不 include 或链接 HTTP、FTP、BT 等具体实现。

原因：

- 核心 API 更稳定。
- 上层可以按需组合协议能力。
- 协议依赖如 libcurl、OpenSSL、libssh 不会污染核心库。

影响：

- 内置协议注册必须由应用入口显式调用 `falcon::register_builtin_protocol_handlers()` 完成（不再使用弱符号隐式覆盖）。
- 新协议应放在 `libfalcon-protocols` 或独立能力模块，而不是放进 core。

## ADR-002：任务创建和任务启动分离

决策：

`DownloadEngine::add_task()` 只创建任务并加入 `TaskManager`，下载由 `start_task(id)` 触发。

原因：

- 上层可以先批量创建任务，再决定启动顺序。
- 更容易实现暂停队列、优先级和持久化恢复。
- RPC/UI 可以在启动前补充或展示任务信息。

影响：

- 文档和示例必须同时展示 `add_task()` 和 `start_task()`。
- 不应再使用历史设计稿里的 `startDownload()` 作为当前 API。

## ADR-003：事件回调是跨入口统一反馈机制

决策：

任务状态、进度、错误和完成结果通过 `IEventListener` / `EventDispatcher` 反馈。

原因：

- CLI、Daemon、Desktop 可以共享同一套下载核心。
- 上层入口可以自行决定展示方式。
- 协议 handler 不需要知道 UI、RPC 或终端细节。

影响：

- 回调不保证发生在 UI 线程。
- 桌面端必须切回 Qt UI 线程后再更新控件。
- 协议实现应避免直接打印用户可见输出。

## ADR-004：三轨扩展边界（编译期内置 / in-tree 静态插件 / C11 稳定 ABI 动态插件）

决策：

- 传输协议（`libfalcon-protocols`，含 `libs/protocols/plugins` 下 ftp/bittorrent/sftp/webdav 等 in-tree 静态子库）与对象存储浏览（`libfalcon-storage`）是编译期集成的 C++ 扩展，经 `IProtocolHandler` / `IResourceBrowser` 进入进程，且必须由应用入口显式注册。
- 网盘与云存储（`libfalcon-drives` + `plugins/drives`）采用 `libs/core/include/falcon/abi/drive_api.h` 定义的 C11 稳定 ABI，支持动态 `MODULE` 插件加载（`PluginLoader` + 版本校验 + `extension(id)`）。
- 应用间共享件（JSON-RPC 客户端、WebSocket 帧协议、`DaemonManager`）既不是协议也不是插件，统一放在 `libs/common`；回收站暂存随上游落在 `libs/task_files`，见 ADR-008。

原因：

- 传输协议与基础存储需要与核心引擎紧密协同，编译期集成可减少跨边界开销。
- 网盘/搜索/配置等厂商适配变化频繁且依赖重（curl/SQLite/OpenSSL/JSON），通过 C11 ABI 隔离可保持 `falcon_drives` 门面零第三方依赖。
- 三轨同名的“插件”目录容易让人误以为共享一套 ABI，显式命名可以避免后续协作者按错误的边界扩展。

影响：

- 新增内置协议：在 `libs/protocols` 实现，由应用入口调用
  `DownloadEngine::register_builtin_handlers(falcon::register_builtin_protocol_handlers)`
  注册；`falcon_core` 不再提供弱符号桩或自动装载。
- 新增网盘/搜索能力：优先遵循 `drive_api.h` C11 ABI 接入 `plugins/drives`。
- 新增跨应用共享件：落在 `libs/common`（ADR-008），不要放进任一 `apps/` 的内部目录。

## ADR-005：对象存储、网盘和搜索不进入 core

决策：

对象存储浏览放在 `libfalcon-storage`，网盘和资源搜索放在 `libfalcon-drives`。

原因：

- 这些能力通常依赖厂商 API、账号态、认证和页面解析。
- 它们的变更频率高于下载任务模型。
- core 应保持通用下载引擎定位。

影响：

- `core` 不应新增云厂商、搜索站点、分享链平台的专属类型。
- 上层应用需要组合 `storage` 或 `drives` 才能获得这些能力。

## ADR-006：RPC 兼容 aria2，但不复制全部 aria2 行为

决策：

Daemon RPC 使用 aria2 风格方法名、GID 和 token，但只实现当前代码能可靠支撑的子集。

原因：

- aria2 兼容性方便接入现有客户端。
- 完整复刻 aria2 的所有选项和 BT/Metalink 行为成本很高。
- Falcon 的内部模型与 aria2 并不完全相同。

影响：

- `system.listMethods` 是当前可用方法的权威入口。
- 文档应明确已支持选项，不应泛称“完整兼容 aria2”。
- 新增 RPC 方法时要先映射到稳定的 core API。

## ADR-007：构建结果是功能可用性的权威来源

决策：

协议或能力是否可用，由 CMake feature、依赖发现、target 链接和运行时注册共同决定。

原因：

- 代码库中存在的插件目录可能默认关闭。
- 依赖缺失会导致 feature 在配置阶段被关闭。
- 某些实现处于迁移或实验状态。

影响：

- 用户文档应写“默认启用”“可选实现”“当前关闭”等状态。
- 测试应显式声明对应 feature 前提。
- 调试时优先检查 `get_supported_protocols()` 和 CMake summary。

## ADR-008：应用共享件下沉 `libs/common`，应用之间零源码耦合

决策：

`apps/daemon`、`apps/desktop`、`apps/swarmd` 之间不得直接编译或 include 对方的源码目录。
被两个及以上应用使用的 RPC 客户端、WebSocket 帧协议和 `DaemonManager`，
统一放在 `libs/common`，以普通 CMake target 形式被链接：

| Target | 内容 |
|--------|------|
| `Falcon::ws_protocol` | RFC 6455 帧编解码（零第三方依赖） |
| `Falcon::daemon_core` | 守护化、信号、pid 文件、停机排水 |

| `Falcon::rpc_client` | JSON-RPC 客户端、aria2 快照转换、WS 事件流客户端 |

原因：

- 旧形态下 `apps/daemon` 直接编译 `../desktop/src/services/trash_store.cpp`，桌面端又反向
  `#include <rpc/json_rpc_client.hpp>` 吃 daemon 内部目录；任一侧重构都会打断另一侧。
- 同一批 `.cpp` 曾在 `falcon_daemon_rpc` 与 `falcon_daemon_rpc_client` 里各编一遍，
  修一处漏一处。
- 共享件放在 `apps/` 之间会通过源码路径把两个应用耦合成事实上的单体。

影响：

- 新增跨应用共享能力先进 `libs/`，禁止 `../<other-app>/src` 形式的 include。
- `libs/common` 随应用交付，不提供独立 vcpkg 端口形态；其 target 挂根部 `FalconTargets`
  导出集，并用 `EXPORT_NAME` 暴露 `Falcon::rpc_client` 等短名（与 `Falcon::core` 同款）。
- 第三方依赖（curl、nlohmann_json）只出现在这四个 target 内，`falcon_drives` 门面的
  零第三方依赖约束不受影响。
