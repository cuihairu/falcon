# 下载流程

本文描述当前公共 `DownloadEngine` 的主流程。它不同于历史设计稿里的 `startDownload()` 或 `DownloadEngineV2::run()` 风格接口。

## 任务创建

使用内置 HTTPS 处理器时，应用需链接启用 HTTP 支持的 `Falcon::protocols`，并在引擎初始化时注册处理器。只链接 `Falcon::core` 的应用可通过 `register_handler` 注入自己的实现。

```cpp
#include <falcon/download_engine.hpp>
#include <falcon/protocols/builtin_handlers.hpp>

// 在应用初始化函数中执行
falcon::DownloadEngine engine;
engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);

falcon::DownloadOptions options;
options.max_connections = 5;
options.output_directory = "downloads";

auto task = engine.add_task("https://example.com/file.zip", options);
```

`add_task()` 内部会做这些事：

- 校验 URL 是否为空。
- 通过 `ProtocolRegistry::get_handler_for_url()` 查找协议处理器。
- 创建 `DownloadTask` 并分配 `TaskId`。
- 将 handler 以非拥有方式挂到 task 上。
- 根据 `DownloadOptions` 计算输出路径。
- 将任务加入 `TaskManager`，但不自动开始下载。

如果 URL 不被任何 handler 支持，会抛出 `UnsupportedProtocolException`。

## 启动任务

任务创建后需要显式启动：

```cpp
if (task) {
    engine.start_task(task->id());
}
```

主流程：

```text
add_task(url, options)
  |
  v
ProtocolRegistry 查找 handler
  |
  v
创建 DownloadTask
  |
  v
TaskManager::add_task()
  |
  v
start_task(id)
  |
  v
TaskManager 调度
  |
  v
IProtocolHandler::download(task, listener)
```

## 协议路由

`ProtocolRegistry` 的 URL 匹配优先级：

- 先从 `://` 前提取 scheme。
- 对 `http`/`https` URL，会先检查 `.m3u8` 或 `.mpd` 是否可交给 HLS handler。
- 如果 scheme 能直接命中 handler，就返回该 handler。
- 如果直接命中失败，则遍历所有 handler 调用 `can_handle(url)`。

这意味着私有协议、magnet、文件扩展名或特殊 URL 形式都可以通过 `can_handle()` 补充识别逻辑。

## 任务状态

典型状态流：

```text
Pending
  |
  v
Preparing
  |
  v
Downloading
  |
  +--> Paused --> Downloading
  |
  +--> Completed
  |
  +--> Failed
  |
  +--> Cancelled
```

`TaskManager` 负责并发控制、优先级队列、等待所有任务完成、暂停/恢复/取消和状态持久化。加载持久化状态时，活跃状态会被安全地恢复为 `Paused`，避免启动时自动继续未确认的下载。

## 事件回调

调用方通过 `IEventListener` 接收事件：

```cpp
class Listener : public falcon::IEventListener {
public:
    void on_progress(const falcon::ProgressInfo& info) override {
        // 更新 UI 或终端进度
    }

    void on_completed(falcon::TaskId id, const std::string& output_path) override {
        // 处理完成结果
    }
};

Listener listener;
engine.add_listener(&listener);
```

主要回调：

| 回调 | 触发时机 |
|------|----------|
| `on_status_changed()` | 任务状态变化 |
| `on_progress()` | 下载进度更新 |
| `on_error()` | 协议、网络或文件错误 |
| `on_completed()` | 任务完成 |
| `on_file_info()` | 获取到文件元信息 |

`EventDispatcher` 支持同步和异步分发。上层不应假定回调一定发生在 UI 线程或调用线程中，桌面端需要通过 Qt 信号/槽或线程安全方式切回 UI。

## 控制操作

公共控制接口：

```cpp
engine.pause_task(task_id);
engine.resume_task(task_id);
engine.cancel_task(task_id);
engine.pause_all();
engine.resume_all();
engine.cancel_all();
engine.wait_all();
```

具体能否暂停、恢复、取消，最终取决于 task 当前状态和对应 handler 的实现质量。协议 handler 应尽量保证这些操作幂等，避免重复调用导致资源泄露或状态错乱。

## 错误边界

- `add_task()` 阶段发现不支持的 URL 会直接抛异常。
- 下载阶段的网络、协议、文件 I/O 错误应通过 task 状态和 `on_error()` 回传。
- 上层入口应负责把异常转换为 CLI 输出、RPC 错误或桌面通知。
- 协议 handler 不应直接退出进程或调用 UI/RPC 层逻辑。
