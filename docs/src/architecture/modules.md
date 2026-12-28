# 模块边界

Falcon 使用 monorepo 管理可独立构建的 CMake target。应用组合这些 target；目录中存在实现不代表该能力在每个构建配置中都启用。

## 下载库依赖

```text
Falcon::download ──→ Falcon::protocols ──→ Falcon::core ──→ Falcon::scheduler
        └────────────────────────────────→ Falcon::core
```

`Falcon::download` 是便于宿主使用的装配入口，提供 `create_download_engine()` 并注册当前构建启用的内置协议。只链接 `Falcon::core` 的宿主需要自行注册协议。`Falcon::scheduler` 是独立的任务调度库，由 core 使用；协议实现不依赖应用 UI、RPC 或具体宿主。

## 主要库

| Target | 当前职责 | 边界 |
|---|---|---|
| `Falcon::scheduler` | 通用任务排队、并发与执行调度 | 不理解下载协议或桌面 UI |
| `Falcon::core` | 任务模型、引擎、协议注册表、执行会话契约、事件与输出生命周期 | 不实现具体网络协议 |
| `Falcon::protocols` | 内置传输协议与协议共用组件 | 通过 core 契约接入，不反向依赖应用 |
| `Falcon::download` | 默认下载工厂及协议装配 | 适合需要 Falcon 内置协议的 C++ 宿主 |
| `Falcon::connects` | 设备身份、发现、配对和设备连接能力 | 下载库可不链接；需要设备能力的宿主单独组合 |
| `falcon_storage` | 远端资源浏览 provider | 负责浏览模型，不是通用下载调度器 |
| `falcon_drives` | 云盘、资源搜索、配置服务及其插件门面 | 不属于下载核心；具体 ABI 和功能可用性以对应接口与构建为准 |
| `libs/common` targets | 被多个应用复用的 RPC、WebSocket、daemon 公共组件 | 不是协议插件或下载引擎的一部分 |
| `libs/task_files` | 任务文件辅助能力 | 由需要文件操作的应用或服务组合 |

## 协议执行契约

新执行路径以 `TransferSession` 表示一次有独立生命周期的执行尝试。协议可以通过 `ITransferProtocol` 创建会话；部分内置 handler 通过 `ITransferSessionProvider` 提供同类会话。`IProtocolHandler` 中保留的旧 task/listener 下载入口用于兼容外部旧 handler；生产 `TaskManager` 不会在原生会话创建失败时回退到该入口，创建失败应明确结束本次任务。

## 应用层

| 应用 | 当前边界 |
|---|---|
| `falcon-cli` | 参数与配置解析、命令行交互，调用下载引擎 |
| `falcon-daemon` | 后台任务、存储、RPC，以及按配置启用的服务 |
| `apps/desktop` | Qt 界面、桌面本地/远程 backend 与系统集成 |
| `apps/browser_extension` | 捕获浏览器下载请求，按配置提交给桌面 IPC 或直接调用 Daemon RPC |
| `apps/swarmd` | Swarm 服务进程；与下载核心通过明确接口协作 |

应用可以编排多个库。UI、RPC 传输细节和终端展示逻辑应留在应用或对应适配库中，不进入通用下载核心。

## 构建选项

根构建的默认值和依赖见[构建特性矩阵](build-features.md)。独立构建子库时，默认值可能不同。

## 依赖规则

- core 只依赖通用抽象和基础设施；不引入某个协议或厂商的业务类型。
- protocols 通过 core 接入。storage、drives、connects 是独立能力库，只有明确需要时才由宿主组合。
- 多个应用需要的实现放入可复用库或明确的服务接口，避免跨应用引用对方 `apps/*/src`。
- 任何面向未来的平台、SDK、播放器数据源或包管理器加速能力，只有在对应实现和交付边界完成后才写成已支持能力。
