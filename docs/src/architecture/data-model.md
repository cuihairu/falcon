# 核心数据模型

本文概述当前公共 C++ 类型和 daemon 存储边界。字段以公共头文件为准；RPC JSON、SQLite schema 和 UI 展示类型是各自边界上的映射，不应直接视为同一套稳定序列化格式。

## 任务与执行

`DownloadTask` 表示一个逻辑下载任务，包含任务 ID、URL、`DownloadOptions`、状态与运行度量、文件信息和输出路径等。它不是一次执行尝试。每次实际尝试由单独的 `TransferSession` 表示，并携带尝试参数、取消/预算/输出能力及事件出口。任务重试或恢复时，会话生命周期与任务生命周期不同。

协议通过 `ProtocolRegistry` 参与 URL 匹配。新协议可以实现 `ITransferProtocol`；仍使用 handler 适配层的内置协议可实现 `ITransferSessionProvider`。在引擎创建任务的路径上，`DownloadTask` 用带空删除器的 `shared_ptr` 引用注册表中的 handler，并不延长其生命周期。直接注册的原生协议可不绑定 handler；handler 不是单次执行对象，实际传输由单独的 `TransferSession` 承担。`IProtocolHandler` 里保留旧 task/listener 下载方法以兼容外部实现，生产 `TaskManager` 不在会话创建失败时回退到它。

## 观察模型

| 类型 | 用途 |
|---|---|
| `TaskId` | core 内部任务标识 |
| `TaskKey` / `TaskGeneration` | 任务身份与执行代次，用于隔离重试、恢复和过期事件 |
| `TaskSnapshot` | 供调用方观察的值快照，避免将可变任务对象作为跨层状态载体 |
| `TaskStatus` | 任务状态；各 RPC 接口可映射为自己的状态文本 |
| `ProgressInfo` | 进度、速度与时间估算等事件数据 |

Daemon 的 RPC GID 是 RPC 层表示，不等于 core 的 `TaskId` 或 `TaskKey`。WebSocket 通知、HTTP 查询和持久化快照可能有不同字段，应通过明确转换层同步。

## `DownloadOptions`

`DownloadOptions` 是单个任务的输入选项，包含输出路径、连接与重试参数、限速、HTTP 请求头/认证/cookie、代理、TLS 校验、续传与分段策略等。具体选项是否被某协议采用取决于协议能力；选项字段存在不代表所有协议都支持。

## 引擎配置

全局并发与速率等配置由引擎/调度层接收，应用负责从 CLI、配置文件、RPC 或 UI 转换后传入。不要把应用配置结构或 daemon 私有存储字段当作 core 公共契约。

## 持久化

Daemon 的任务存储层保存任务记录和可恢复所需数据。存储负责读写记录，不自行启动网络传输；daemon 服务层决定何时恢复任务、如何处理不完整记录和运行时策略。不同数据库功能受构建选项及依赖约束。

## 远端资源与网盘结果

`RemoteResource` 属于 storage 的远端浏览模型，不等同于下载任务。云盘/资源搜索返回的识别信息也不必然代表已有可下载 URL；调用方应区分平台识别、认证状态、资源解析和最终传输能力。
