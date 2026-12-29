# MOB-002 移动端与远程执行后端抽象

## 目标与边界

统一描述三类执行后端：原生引擎（`NativeEngine`）、系统传输代理（`SystemTransferAgent`）和远程 Daemon（`RemoteDaemon`），衔接 ARCH-019 的桌面本地/远程行为一致要求。原生引擎保留既有 `TransferSession` 作为真实传输原语；系统传输代理显式区分「系统调度应用执行」（`AppScheduled`，操作系统调度应用唤醒，传输仍由应用进程执行）与「系统接管传输」（`SystemOwned`，如 Android DownloadManager / iOS URLSession / HarmonyOS request.agent）；远程 Daemon 保持与本地后端相同的创建、查询、暂停、恢复、取消语义。

公共契约在 `<falcon/execution_backend.hpp>`，实现位于 `libs/core/src/execution_backend.cpp`，仅依赖 `falcon_core` 与标准库，不引入平台 SDK 或 Qt。

## 契约

* `ExecutionBackendKind`：`NativeEngine` / `SystemTransferAgent` / `RemoteDaemon`。
* `SystemAgentMode`：`None` / `AppScheduled` / `SystemOwned`；仅 `SystemTransferAgent` 允许两种非 `None` 模式，注册时强校验。
* `ExecutionCapability`：`Create`、`Query`、`Pause`、`Resume`、`Cancel`、`DeferredStart`。`DeferredStart` 显式表达是否支持 `start_immediately=false`，使远程或系统后端不能静默忽略「暂不启动」的用户意图（ARCH-019）。
* `ExecutionBackendDescriptor`：后端自报类型、代理模式与能力集合；`ExecutionCapabilityDecision` 返回 `allowed`、`reason_code`、`message`。
* `ExecutionBackendRequest`：`task_id`、`backend_session_id`、`url`、`output_path`、`generation`、`start_immediately`。
* `ExecutionBackendSnapshot`：会话 ID、类型、代理模式、状态（`Created`/`Running`/`Paused`/`Completed`/`Cancelled`/`Failed`）、累计字节、总长度、代次与 `reason_code`。
* `ExecutionBackendResult`：`ok`、快照与结构化 `reason_code` / `message`。
* `ExecutionBackendRouter`：按 `(kind, agent_mode)` 注册后端；转发前先做请求合法性、能力声明与 `DeferredStart` 闸门检查。任何不支持的操作都返回 `ok=false`、`reason_code=unsupported_capability` 并附带后端声明的具体原因，绝不触达后端状态或产生副作用；未注册返回 `backend_not_registered`，非法请求/会话返回 `invalid_request` / `invalid_session`。
* `NativeExecutionBackend`：注入任务级控制钩子（`create`/`query`/`pause`/`resume`/`cancel`），并提供 `set_session_factory()` / `create_native_session(const TransferSessionParameters&)` 将现有 `ProtocolRegistry::create_native_session` 作为原生传输原语挂载；未接线的钩子返回 `hook_missing`，不改变既有 `TransferSession` 的暂停屏障、取消谓词和写屏障契约。

## 验证

`libs/core/tests/unit/execution_backend_test.cpp` 6 项 GTest（`MOB-002` 标签）以三种可配置模拟后端覆盖：

1. 原生引擎、系统调度应用执行、系统接管传输、远程 Daemon 四类组合统一执行 `create(start_immediately=false) → resume → query → pause → resume → cancel`，验证 `DeferredStart` 不产生唤醒/系统移交/远程 RPC，代次与状态一致。
2. `AppScheduled` 记录应用调度唤醒次数、`SystemOwned` 记录系统移交次数，证明两种系统代理模式语义分离。
3. 系统接管后端动态撤销 `Resume`（`system_transfer_resume_requires_reissue`）与远程 Daemon 撤销 `DeferredStart`（`remote_daemon_ignores_start_immediately`）后，router 返回 `unsupported_capability` 且后端调用计数与会话状态零变化。
4. 非法请求与未知会话在触达后端前被拒绝，返回 `invalid_request` / `invalid_session`。
5. `NativeExecutionBackend` 保留 `TransferSession` 工厂与参数对象，未接线钩子明确返回 `hook_missing`。
6. 非法 descriptor、重复注册与未注册后端均明确拒绝。

实测 Windows MSVC Ninja Release：`MOB-002` 6/6，连同 `MED-001..MED-012` 93 项与 `SDK-001`/`SDK-010` 5 项守卫共 104/104 通过；`falcon_core_tests` 505/505 通过。

## 诚实边界

本项交付的是后端契约、能力闸门与模拟后端验证，不包含 Android/iOS/HarmonyOS 系统 API 的真实接线、远程 Daemon 会话的真实网络调用或系统接管任务重启后的关联对账（分别属 MOB-005、MOB-007、MOB-014～016 范围）。真实后端接入时需保持 `DeferredStart` 与 `generation` 字段；系统接管后重启关联必须遵守 MOB-003 的任务标识持久化契约。
