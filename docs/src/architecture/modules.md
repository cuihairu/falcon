# 模块边界

Falcon 当前采用 monorepo 组织。每个核心能力都有独立 CMake target，上层应用按需链接对应 target。

## Target 关系

```text
Falcon::core
  ^
  |
  +-- Falcon::protocols
  +-- Falcon::storage
  +-- Falcon::drives
  +-- Falcon::daemon_core / Falcon::ws_protocol / Falcon::rpc_client
      （libs/common，服务 daemon / desktop / swarmd）

falcon-cli
falcon-daemon
falcon-desktop
  |
  +-- 按需链接 core/protocols/storage/drives/common
```

根目录还保留了聚合 target `Falcon::falcon`，用于兼容历史用法。新代码应优先按需链接具体模块，避免把不需要的功能隐式带入最终产物。

## `libfalcon-core`

职责：

- 下载任务模型：`DownloadTask`、`DownloadOptions`、`TaskStatus`、`ProgressInfo`。
- 下载引擎入口：`DownloadEngine`。
- 任务调度：`TaskManager`。
- 事件分发：`EventDispatcher` 与 `IEventListener`。
- 协议抽象：`IProtocolHandler` 与 `ProtocolRegistry`。

不应放入：

- 具体 HTTP/FTP/BT 实现。
- 对象存储厂商 SDK 或账号态逻辑。
- Qt、CLI 终端渲染、RPC 协议细节。

## `libfalcon-protocols`

职责：

- 标准下载协议实现，例如 HTTP/HTTPS、FTP、BitTorrent、SFTP、Metalink。
- 私有协议处理器，例如 Thunder、QQDL、FlashGet、ED2K、HLS/DASH。
- 协议层辅助组件，例如分段下载、增量下载、文件哈希、socket pool、event poll、命令系统。
- 向 `ProtocolRegistry` 注册当前构建中启用的内置 handler。

该模块依赖 `falcon_core`，但 `falcon_core` 不反向依赖它。

## `libfalcon-storage`

职责：

- 对象存储和远端资源浏览。
- S3、OSS、COS、Kodo、Upyun 等资源浏览器。
- `ResourceBrowser` 抽象和 `BrowserFactory`。
- 云存储 URL 协议解析工具。

该模块关注“列目录、查资源、解析对象存储路径”等能力，不应承担通用下载引擎职责。

## `libfalcon-drives`

职责：

- 网盘、分享链、资源搜索和账号态能力。
- 配置管理、搜索引擎配置、云存储插件抽象。
- 面向资源发现和远端服务集成的扩展。

`drives` 和 `storage` 都依赖 `core`，但二者不应相互硬绑定。需要协作时应通过稳定接口或上层编排完成。

## `libfalcon-common`

职责（原先散落在 `apps/daemon` 与 `apps/desktop` 内部目录，现在下沉为库）：

- `falcon_ws_protocol`：RFC 6455 WebSocket 帧协议层（零第三方依赖）。
- `falcon_daemon_core`：守护化、信号、pid 文件、停机排水。

- `falcon_daemon_rpc_client`：JSON-RPC 客户端、aria2 快照转换、WS 事件流客户端。

这四项被 `falcon-daemon`、`falcon-desktop`、`falcon-swarmd` 共同消费，所以放在 `libs/`
而不是任何一个应用的源码树里——应用之间不得互相引用内部目录。第三方依赖（curl、
nlohmann_json）只在这几个 target 内出现，`falcon_drives` 门面的零依赖约束不受影响。

## 应用层模块

| 模块 | 职责 |
|------|------|
| `falcon-cli` | 命令行参数解析、终端进度展示、批量 URL、信号处理 |
| `falcon-daemon` | 守护进程管理、任务存储、JSON-RPC/XML-RPC/WebSocket 服务 |
| `apps/desktop` | Qt6 桌面 UI、剪贴板监听、系统托盘、浏览器扩展 IPC、主题与页面管理 |
| `apps/browser_extension` | 浏览器侧捕获下载请求，并通过本地 IPC 发送给桌面端 |

应用层可以组合多个能力模块，但不要把 UI/RPC/终端特有逻辑下沉到 `core`。

## 构建开关

顶层 CMake 暴露了按需构建选项：

| 选项 | 默认值 | 说明 |
|------|--------|------|
| `FALCON_BUILD_TESTS` | `ON` | 构建测试 |
| `FALCON_BUILD_EXAMPLES` | `ON` | 构建示例 |
| `FALCON_BUILD_CLI` | `ON` | 构建 CLI |
| `FALCON_BUILD_DAEMON` | `ON` | 构建 Daemon |
| `FALCON_BUILD_DESKTOP` | `ON` | 构建桌面端 |
| `FALCON_ENABLE_HTTP` | `ON` | 启用 HTTP/HTTPS handler |
| `FALCON_ENABLE_FTP` | `ON` | 启用 FTP handler |
| `FALCON_ENABLE_BITTORRENT` | `OFF` | 启用 BitTorrent handler |
| `FALCON_ENABLE_SFTP` | `OFF` | 启用 SFTP handler |
| `FALCON_ENABLE_HLS` | `OFF` | 启用 HLS/DASH handler |

依赖缺失时，相关 feature 可能在配置阶段被禁用。判断某个协议是否可用，应以构建日志、CMake cache 和 `DownloadEngine::get_supported_protocols()` 为准。

## 依赖约束

- `core` 只能依赖通用基础库和公共抽象。
- `protocols/storage/drives` 只能向下依赖 `core`，不要互相形成横向硬依赖。
- `CLI/Daemon/Desktop` 可以依赖多个能力库，但业务编排应留在应用层。
- 新增第三方服务时优先放到 `storage` 或 `drives`，不要塞进 `core`。
