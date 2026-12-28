# 下载流程

## 创建和启动

通过 `Falcon::download` 工厂创建引擎时，工厂会注册当前构建启用的内置协议。只链接 `Falcon::core` 的宿主需自行注册协议。

```cpp
#include <falcon/download.hpp>

auto engine = falcon::create_download_engine();
falcon::DownloadOptions options;
options.output_directory = "downloads";

auto task = engine->add_task("https://example.com/file.zip", options);
engine->start_task(task->id());
```

`add_task()` 校验并路由 URL、创建任务并准备输出路径；它不启动传输。`start_task(id)` 将任务提交给调度层。未注册或不支持的 URL 会以协议错误返回。

## 执行路径

```text
add_task(url, options)
  → ProtocolRegistry 选择协议
  → 创建 DownloadTask
  → start_task(id)
  → TaskManager / Scheduler
  → 创建本次尝试的 TransferSession
  → 执行、校验并提交输出
  → 状态与事件交给宿主
```

新协议可实现 `ITransferProtocol`，提供协议名、scheme、URL 匹配、文件信息查询和会话创建。兼容 handler 也可通过 `ITransferSessionProvider` 创建会话。TaskManager 不会在原生会话创建失败时调用 `IProtocolHandler::download()` 兜底。

## 输出与进度

会话通过受约束的输出接口写入文件；暂停、取消和完成收尾由 core 的写入屏障及输出提交流程协调。协议可按自身能力使用顺序流或分段写入。是否支持范围请求、续传、校验或多源，必须由具体协议实现和配置决定，不能从 `DownloadOptions` 字段存在推断。

任务进度和结果通过 core 事件及快照供宿主观察。daemon 持久化、RPC 状态映射、桌面模型和 CLI 输出属于宿主侧职责。

## 并发和状态

Scheduler 承担通用执行调度；TaskManager 管理下载任务状态及其执行尝试。任务的队列并发和协议内部的连接/分片并发是不同层级，协议仍须遵守会话预算和取消语义。

```text
Pending → Downloading → Completed
              ├→ Paused → Pending → 新尝试
              ├→ Failed
              └→ Cancelled
```

实际状态变化还受协议准备、重试和持久化恢复路径影响。异步监听器的完成顺序及 daemon 恢复/停机一致性属于持续治理项，见[架构评审](https://github.com/cuihairu/falcon/blob/main/docs/design/architecture-review-2026-12-27.md)。
