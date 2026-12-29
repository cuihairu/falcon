# 模块边界

Falcon 使用 monorepo 管理可独立构建的 CMake target。应用组合这些 target；目录中存在实现不代表该能力在每个构建配置中都启用。

## 实际 CMake 目标与依赖方向

```text
Falcon::scheduler  (libs/scheduler)
        ↑
Falcon::core       (libs/core)              ──→ Threads, 可选 OpenSSL/spdlog
        ↑
Falcon::protocols  (libs/protocols)         ↑
        ↑                                   │
Falcon::download   (libs/download) ─────────┘

Falcon::connects   (libs/connects)          ──→ OpenSSL::Crypto（独立，不链 core）
falcon_task_files  (libs/task_files)        ──→ Falcon::core, Falcon::protocols, nlohmann_json
falcon_ws_protocol / falcon_daemon_core / Falcon::rpc_client  (libs/common)
falcon_account_device_client / falcon_swarm_client  (libs/clients, ARCH-026)
falcon_storage / falcon_drives              (libs/storage, libs/drives)
```

`Falcon::download` 是便于宿主使用的装配入口，提供 `create_download_engine()` 并注册当前构建启用的内置协议。只链接 `Falcon::core` 的宿主需要自行注册协议。`Falcon::scheduler` 是独立的任务调度库，由 core 使用；协议实现不依赖应用 UI、RPC 或具体宿主。

`libs/clients` 在 `apps/` 之前定义账号设备客户端和 swarm 客户端，消费端在自身 CMakeLists 中显式 `if(TARGET ...)` 链接并定义能力宏；根脚本不再事后补链。`libs/common` 提供 WebSocket 帧协议、daemon 生命周期和 RPC 客户端；`libs/task_files` 提供共享任务文件操作服务，由桌面 local/remote 两个后端复用。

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
| `falcon_ws_protocol` / `falcon_daemon_core` / `falcon_daemon_rpc_client` | `libs/common` 内被多个应用复用的 WebSocket 帧协议、daemon 生命周期与 RPC 客户端 | 不引入 Qt、drives 或设备服务 |
| `falcon_account_device_client` / `falcon_swarm_client` | `libs/clients` 内独立声明的跨应用复用客户端（`Falcon::account_client` / `Falcon::swarm_client`） | 分别受 `FALCON_BUILD_ACCOUNTD` / `FALCON_BUILD_SWARMD` 控制；消费端显式依赖，关闭时无隐式链接 |
| `falcon_task_files` | 任务文件辅助能力与共享文件操作服务 | 由需要文件操作的应用或服务组合；不引入 Qt |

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
- 依赖方向由 `scripts/check_cmake_dependency_direction.py`（CTest `ARCH027.*`，含允许/禁止自测）与 `scripts/check_sdk_dependency_direction.py`（`DLC108b.*`）自动校验；`scripts/check_shared_client_dependencies.py`（`ARCH026.*`）校验消费端显式声明。新增跨库链接时须先更新对应规则与文档。
