# 架构总览

本文档整理 Falcon 当前代码库中的实际架构。这里描述的是已经进入仓库的 CMake target、公共头文件和运行时组件，不把历史设计稿或未来 SPI 规划当成当前能力。

## 设计目标

Falcon 是一个面向多入口形态的 C++ 下载能力集合。核心设计目标是：

- 让下载引擎保持稳定、轻量，避免绑定具体协议实现。
- 将 HTTP、FTP、BitTorrent、私有协议、对象存储和网盘能力拆到独立模块。
- 让 CLI、Daemon、Desktop 等入口按需组合依赖，而不是共享一个庞大的单体库。
- 通过事件回调把任务状态、进度、错误和完成结果统一传递给上层。

## 分层视图

```text
应用层
├── apps/desktop              Qt6 桌面端
├── apps/browser_extension    浏览器扩展
├── packages/falcon-cli       命令行工具
└── packages/falcon-daemon    后台服务与 RPC

能力层
├── libfalcon-protocols       标准下载协议与协议辅助能力
├── libfalcon-storage         对象存储与远端资源浏览
├── libfalcon-drives          网盘、分享链、资源搜索与配置管理
└── libfalcon-common          daemon/desktop/swarmd 共享的 RPC 客户端、WS 帧、DaemonCore

核心层
└── libfalcon-core            任务模型、下载引擎、事件系统、协议注册接口
```

核心依赖方向：

```text
falcon_protocols  ->  falcon_core
falcon_storage    ->  falcon_core
falcon_drives     ->  falcon_core
falcon_common     ->  falcon_core
```

`falcon_core` 不依赖 `protocols/storage/drives` 的具体实现。内置协议注册由应用入口显式调用 `falcon::register_builtin_protocol_handlers()`（实现在 `libfalcon-protocols`）完成，core 只保留 `IProtocolHandler` 抽象。

## 核心组件

| 组件 | 位置 | 职责 |
|------|------|------|
| `DownloadEngine` | `libfalcon-core` | 对外主入口，创建任务、控制任务、维护监听器和协议注册表 |
| `TaskManager` | `libfalcon-core` | 管理任务集合、队列、并发控制、持久化和状态迁移 |
| `ProtocolRegistry` | `libfalcon-core` | 注册协议处理器，并根据 URL 查找合适的 handler |
| `IProtocolHandler` | `libfalcon-core` | 协议处理器统一接口 |
| `EventDispatcher` | `libfalcon-core` | 分发状态、进度、错误、完成等事件 |
| `SegmentDownloader` | `libfalcon-protocols` | 分段下载辅助能力 |
| `ResourceBrowser` | `libfalcon-storage` | 对象存储和远端目录浏览抽象 |

## 数据流概览

```text
调用方
  |
  | add_task(url, options)
  v
DownloadEngine
  |
  | 通过 URL 查询 handler
  v
ProtocolRegistry
  |
  | 创建 DownloadTask，并交给 TaskManager
  v
TaskManager
  |
  | start_task(id)
  v
IProtocolHandler::download(task, listener)
  |
  | 进度/状态/错误/完成事件
  v
EventDispatcher -> IEventListener
```

## 当前边界

- 当前协议处理器以进程内 C++ 对象注册为主，不是稳定的外部动态插件 ABI。
- `ProtocolRegistry` 支持运行时手动注册 handler，但内置协议是否存在由 CMake feature 和链接结果决定。
- `DownloadEngineV2`、命令系统、事件轮询和 socket pool 属于协议库里的底层能力，不等同于当前公共 `DownloadEngine` 的主入口。
- 根目录 `docs/*.md` 多数是历史设计、迁移计划或归档材料，当前维护文档以 `docs/src/` 为准。

## 继续阅读

- [模块边界](./modules.md)：每个 package 的职责、依赖和构建开关。
- [下载流程](./download-flow.md)：从 URL 到事件回调的完整生命周期。
- [数据模型](./data-model.md)：任务、选项、事件、资源和持久化记录的字段边界。
- [扩展点](./extensibility.md)：如何扩展协议、对象存储和上层入口。
- [RPC 与 IPC](./rpc-ipc.md)：Daemon RPC 与桌面端浏览器扩展 IPC 的边界。
- [运行时入口](./runtime.md)：CLI、Daemon、Desktop、浏览器扩展如何组合核心能力。
- [桌面下载后端：进程内 vs 纯 daemon 客户端](./desktop-backend-decoupling.md)：双后端现状、切换代价与验收线。
- [构建特性矩阵](./build-features.md)：CMake 开关、依赖和模块启用关系。
- [架构决策](./decisions.md)：当前已经落地或需要长期保持的设计约束。
