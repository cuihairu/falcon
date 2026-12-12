# 数据模型

本文整理 Falcon 当前公共头文件和 daemon 存储层中的核心数据结构。这里重点说明字段职责和边界，不把内部实现细节当作稳定序列化协议。

## 标识类型

基础类型定义在 `falcon/types.hpp`：

| 类型 | 含义 |
|------|------|
| `TaskId` | 下载任务 ID，`0` 表示无效任务 |
| `CommandId` | 命令系统 ID，主要用于协议层底层能力 |
| `SegmentId` | 分段下载的分片 ID |
| `Bytes` | 字节数 |
| `BytesPerSecond` | 下载速度 |
| `TimePoint` | `std::chrono::steady_clock` 时间点 |
| `Duration` | `std::chrono::steady_clock` 持续时间 |

Daemon RPC 为兼容 aria2，会把 `TaskId` 转成 16 位十六进制 GID。这个 GID 是 RPC 表示层，不是 core 内部主键类型。

## 任务状态

`TaskStatus` 定义在 `falcon/event_listener.hpp`：

| 状态 | 含义 |
|------|------|
| `Pending` | 已创建，等待启动或排队 |
| `Preparing` | 获取文件信息或准备下载 |
| `Downloading` | 正在下载 |
| `Paused` | 用户暂停 |
| `Completed` | 下载完成 |
| `Failed` | 下载失败 |
| `Cancelled` | 用户取消 |

RPC 层会把这些状态映射为 aria2 风格字符串，例如 `Downloading` 对应 `active`，`Completed` 对应 `complete`，`Cancelled` 对应 `removed`。

## `DownloadOptions`

`DownloadOptions` 是单个下载任务的配置输入：

| 字段 | 说明 |
|------|------|
| `max_connections` | 分段下载最大并发连接数 |
| `timeout_seconds` | 连接超时 |
| `max_retries` / `retry_delay_seconds` | 重试次数和初始等待 |
| `output_directory` / `output_filename` | 输出目录和文件名 |
| `speed_limit` | 单任务限速，`0` 表示不限速 |
| `resume_enabled` / `resume_if_exists` | 断点续传开关，当前存在兼容别名 |
| `user_agent` / `headers` / `referer` | HTTP 请求相关参数 |
| `proxy` / `proxy_username` / `proxy_password` / `proxy_type` | 代理配置 |
| `verify_ssl` | HTTPS 证书校验 |
| `cookie_file` / `cookie_jar` | cookie 读写文件 |
| `http_username` / `http_password` | HTTP 认证 |
| `min_segment_size` / `adaptive_segment_sizing` | 分段策略 |
| `progress_interval_ms` | 进度事件间隔 |
| `create_directory` / `overwrite_existing` | 文件输出行为 |

应用层负责把 CLI 参数、RPC 参数或 UI 输入转换成 `DownloadOptions`。协议 handler 只读取与自身相关的字段。

## `EngineConfig`

`EngineConfig` 是 `DownloadEngine` 的全局配置：

| 字段 | 说明 |
|------|------|
| `max_concurrent_tasks` | 最大并发任务数 |
| `global_speed_limit` | 全局限速，当前会触发配置变更事件 |
| `enable_disk_cache` / `disk_cache_size` | 磁盘缓存配置 |
| `log_level` | 日志级别 |
| `temp_extension` | 下载临时文件扩展名 |
| `auto_start` | 自动启动队列任务的意图字段 |

实际并发控制由 `TaskManager` 执行。`DownloadEngine` 构造时会把 `max_concurrent_tasks` 下发给 `TaskManagerConfig`。

## `DownloadTask`

`DownloadTask` 表示一次下载操作。它保存：

- 不可变任务输入：`TaskId`、URL、`DownloadOptions`。
- 运行状态：`TaskStatus`、总大小、已下载字节、当前速度、优先级。
- 输出信息：输出路径、错误信息、文件元信息。
- 控制标记：取消请求、暂停请求。
- 协议连接：当前 task 持有一个非拥有语义的 handler 引用。
- 事件连接：内部 listener 用于把任务事件传给调度层。

调用方可以查询 task 状态，也可以调用 `pause()`、`resume()`、`cancel()`、`wait()`。更常见的上层入口是通过 `DownloadEngine` 控制任务，避免绕过 `TaskManager`。

## 文件和进度信息

`FileInfo` 描述远端文件：

| 字段 | 说明 |
|------|------|
| `url` | 来源 URL |
| `filename` | 文件名 |
| `content_type` | MIME 类型 |
| `total_size` | 文件总大小，未知时为 `0` |
| `supports_resume` | 是否支持断点续传 |
| `last_modified` | 远端修改时间 |

`ProgressInfo` 是进度回调载体：

| 字段 | 说明 |
|------|------|
| `task_id` | 对应任务 |
| `downloaded_bytes` | 已下载字节 |
| `total_bytes` | 总字节数 |
| `speed` | 当前速度 |
| `progress` | `0.0` 到 `1.0` |
| `elapsed` | 已耗时 |
| `estimated_remaining` | 预计剩余时间 |

## 持久化记录

Daemon 的 `TaskStorage` 使用 `TaskRecord` 表示持久化记录。它包含 task 的快照字段、`DownloadOptions`、创建/更新时间和可选完成时间。

存储层边界：

- 只在 SQLite3 可用时启用。
- 对外提供 CRUD、按状态查询、进度更新、状态更新和清理接口。
- 任务恢复需要由 daemon 或上层编排决定，不应让存储层直接启动下载。

## 远端资源模型

`libfalcon-storage` 的 `RemoteResource` 面向远端资源浏览：

| 字段 | 说明 |
|------|------|
| `name` / `path` | 资源名称和完整路径 |
| `type` | 文件、目录、符号链接等类型 |
| `size` | 文件大小 |
| `permissions` | 类 Unix 权限模型 |
| `owner` / `group` | 所有者信息 |
| `modified_time` / `created_time` / `accessed_time` | 时间信息 |
| `mime_type` / `etag` | HTTP 或对象存储元数据 |
| `metadata` | provider 额外字段 |

该模型用于浏览和展示远端资源，不等同于下载任务。

## 网盘提取结果

`libfalcon-drives` 的 `CloudExtractionResult` 刻意区分两个状态：

- `success=true`：已经拿到可直接下载的 URL。
- `recognized=true` 且 `success=false`：识别到平台和元数据，但还需要账号、客户端或平台 API。

这个区分很重要。上层 UI 或 CLI 不应把“识别成功”误判为“可以直接下载”。
