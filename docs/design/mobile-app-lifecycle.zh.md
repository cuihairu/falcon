# MOB-007 应用生命周期与后台执行策略

## 目标与边界

结合 MOB-002 执行后端抽象、MOB-003 外部任务关联与 MOB-005 宿主持久化/恢复，定义移动端应用在前后台切换、后台执行时间到期与进程无预告退出时的可恢复行为。实现位于 `<falcon/app_lifecycle_policy.hpp>` 与 `libs/core/src/app_lifecycle_policy.cpp`，仅依赖 `falcon_core`，不含平台 SDK 回调接线。

## 契约

* `AppLifecycleState`：`Foreground`、`Background`、`ExecutionBudgetExpired`、`ProcessTerminated`；`LifecycleEvent` 携带 `now_ms`、`remaining_budget_ms` 与 `unscheduled_exit`。
* `LifecyclePolicyConfig`：`allow_background_transfer`（后台是否允许继续传输）、`checkpoint_interval_ms`、`budget_checkpoint_threshold_ms`。
* `mark_user_paused` / `mark_user_resumed` 同时更新内存意图集与 `IHostTaskStore` 中记录的 `user_paused`、`run_requested` 与状态，确保重启后的 MOB-005 恢复不会误把用户暂停的任务当成活动任务。
* `update_checkpoint()` 按 `(generation, revision)` 单调写入已下载字节并刷新持久化；旧代次更新返回 `stale_generation`。
* `on_event()` 对每个活动任务返回 `LifecycleDecision` 并按需持久化：
  * `Foreground`：仅恢复由策略暂停（`policy_paused_`）且非用户暂停的任务（`Resume` / `policy_pause_resumed`）；用户暂停任务始终 `Skip` / `user_paused_kept_paused`。
  * `Background`：允许后台传输时仅保存检查点（`SaveCheckpoint` / `background_checkpoint_saved`）；不允许时策略暂停并保存检查点（`PauseAndCheckpoint` / `background_policy_paused`），用户暂停任务不变。
  * `ExecutionBudgetExpired`：系统接管（`SystemOwned`）任务保持 `run_requested=true` 并交还 OS（`SuspendForSystemOwnership` / `system_owned_handoff`）；原生/系统调度应用任务暂停并保存检查点（`execution_budget_checkpoint`）。
  * `ProcessTerminated`：系统接管任务保留启动意图供重启重关联（`system_owned_termination_checkpoint`）；原生进程内任务降级为暂停且 `run_requested=false`（`unscheduled_exit_checkpoint`），绝不自动重启。
* `rebind_after_restart(probe)`：先经 MOB-003 `ExternalTaskLinkStore::reconcile(probe)` 与 MOB-005 `HostTaskRecovery::recover()`，再只为 `SystemOwned`、外部任务仍存在、未清除过期、且宿主记录 `run_requested && !user_paused && !terminal` 的任务返回 `rebound=true` / `system_owned_rebound`；暂停、取消、过期或原生任务均 `Skip`。

## 验证

`libs/core/tests/unit/app_lifecycle_policy_test.cpp` 6 项 GTest（`MOB-007` 标签）覆盖：

1. 后台策略暂停与回前台仅恢复策略暂停任务，用户暂停任务始终保持暂停。
2. 允许后台传输时只保存检查点、不暂停任务，已下载字节保留。
3. 执行时间到期区分原生暂停与系统接管移交，`run_requested` 语义正确。
4. 无预告退出保存检查点；重启后系统接管任务经 MOB-003 对账重新关联 `os-task-106`。
5. 用户暂停或外部任务消失的系统接管任务不会被重绑定。
6. 检查点更新拒绝旧代次并单调持久化。

实测 Windows MSVC Ninja Release：`MOB-007` 6/6，连同 `MOB-002..005` 32、`MED-001..MED-012` 93 与 `SDK-001`/`SDK-010` 5 项共 136/136 通过；`falcon_core_tests` 505/505 通过。

## 诚实边界

本项模拟生命周期事件并验证持久化、暂停意图与重关联决策；真实的 Android Activity/Service 回调、iOS 后台执行时间到期通知和 HarmonyOS 进程回收钩子仍属 MOB-014～016 接入范围。策略状态在进程内以集合跟踪 `policy_paused_`，宿主需在恢复时通过 `mark_user_paused` / `mark_user_resumed` 同步外部用户意图。
