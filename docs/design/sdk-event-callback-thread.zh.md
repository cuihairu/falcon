# MOB-009 宿主指定事件回调线程

## 1. 契约

`falcon::EventCallbackExecutor` 定义宿主回调执行器：

```cpp
using EventCallbackExecutor = std::function<void(std::function<void()> callback)>;
```

- `DownloadEngine::set_event_callback_executor(EventCallbackExecutor)` 与 `EventDispatcher::set_callback_executor(...)` 设置执行器；`nullptr` 恢复默认行为（回调仍在分发器内部工作线程执行）。
- 执行器负责把回调投递到宿主自己的线程/FIFO 队列（如 Qt 主线程 run loop）。执行器必须保留提交顺序，同任务事件顺序由此保证。
- `DownloadEngine::drain_event_callbacks()` / `EventDispatcher::drain_callbacks()` 等待「正在分发的事件完成 + 已投递的宿主回调全部完成 + 分发器运行时队列已排空」；宿主销毁执行器线程前必须先调用排空接口。分发器从未 `start()` 或已 `stop(false)` 时不存在消费队列的工作线程，排空不会等待残留队列，避免析构死锁（既有 `EventDispatcherTest.DropWhenNotRunning`）。
- 回调内不得调用 `remove_listener` / `clear_listeners` / `set_callback_executor` / `stop`（内部以 `thread_local` 守卫跳过排空，避免自锁）；应在回调外完成注销与销毁。

## 2. 在途回调与注销保证

监听器注册项携带 `shared_ptr<atomic<bool>> active`：

1. `remove_listener()` / `clear_listeners()` 先在 `listeners_mutex_` 下把对应注册项置为 inactive 并摘除，随后（非回调线程）调用 `drain_callbacks()`。
2. `process_event()` 在持 `listeners_mutex_` 与 `queue_mutex_` 时快照当前注册项列表并对每个已投递回调递增 `pending_callbacks_`；回调执行前逐项检查 `active`，注销后的回调成为 no-op。
3. `worker_loop` 用 `delivery_mutex_` 串行化出队与投递，顺序与状态提交顺序一致；`processing_events_` 与 `pending_callbacks_` 共用 `queue_mutex_` 与 `drained_cv_`，让 `drain_callbacks()` 在单一谓词上覆盖在途事件与宿主回调。

慢 UI 不会阻塞关键状态提交：引擎状态在任务/协议线程提交并独立写入持久化通道，事件队列有界（`max_queue_size`，默认 10000），相邻进度事件在同任务内合并；UI 阻塞只会延后通知，不会丢弃终态事件或阻塞状态机。

## 3. 验证

`libs/core/tests/unit/event_callback_executor_test.cpp` 6/6 通过：

- `RunsCallbacksOnHostThread`：状态/进度/错误/完成回调均在宿主线程执行。
- `PreservesTaskOrderAndCoalescesProgress`：同任务状态夹住进度、进度严格递增且合并。
- `UnregisterDrainsInFlightHostCallback`：回调阻塞期间 `remove_listener()` 等待排空，返回后零回调。
- `DrainBeforeHostThreadDestruction`：`drain_callbacks()` 后再结束宿主线程无残留回调。
- `SlowUiDoesNotBlockStateCommitEnqueue`：UI 阻塞时终态提交入队成功、进度合并、零丢弃。
- `EngineForwardsExecutorAndNullRestoresDefault`：引擎转发与 `nullptr` 恢复默认。

回归验证：`falcon_core_tests` 全量 505/505；`EventDispatcherTest.*` 13/13 与 `EventCallbackExecutorTest.*` 6/6；连同 SDK-001/010/022、MOB-001/006/010、DLC-080 相关 CTest 35/35 通过。

回归边界：本测试以单线程 FIFO 宿主队列验证执行器契约与分发器排空逻辑；具体 Qt/移动端 UI 线程接入由宿主侧集成负责。
