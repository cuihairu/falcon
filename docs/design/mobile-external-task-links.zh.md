# MOB-003 Falcon 任务与外部任务关联持久化

## 目标与边界

衔接 ARCH-011（任务检查点与重启语义）和 ARCH-018（系统任务持久化关联），以及 MOB-002 的执行后端抽象。核心问题是：提交到原生引擎、系统传输代理或远程 Daemon 后，进程可能在外部任务标识写回前退出；系统任务也可能在后台完成或消失；若重启对账盲目重建，会产生重复下载或覆盖用户暂停/取消的新状态。

`<falcon/external_task_link.hpp>` 与 `libs/core/src/external_task_link.cpp` 提供仅依赖 `falcon_core` 的持久化关联日志，不绑定 SQLite 或任何平台 SDK，可被移动端独立宿主和桌面共享使用。

## 契约

* `ExternalTaskLink` 记录：`task_id`、执行后端（`ExecutionBackendKind`）、系统代理模式（`SystemAgentMode`）、本地会话 ID `backend_session_id`（提交前即写入）、外部/系统任务 ID `external_task_id`（写回后登记）、执行代次 `generation`、用户意图（`Run`/`Paused`/`Cancelled`）、状态（`PendingBind`/`Bound`/`Completed`/`Cancelled`/`Orphaned`）、单调 `revision` 与 `observed_bytes`。
* 写入时序：`record_pending_bind()` 必须在向后端提交之前完成并落盘；`bind_external_id()` 在外部标识返回后写入；`update_user_intent()` 与 `observe_external_completion()` 均受 `(generation, revision)` 单调顺序约束。
* 文件格式为追加式单行记录：`V1|<hex字段...>|<FNV-1a 64 校验>`，全 ASCII 避免分隔符转义与编码歧义；恢复时遇到校验失败、畸形或撕裂尾行即截断到该行起点，健康记录保留，并可继续追加。
* `reconcile(probe)` 以注入的 `ExternalTaskProbe` 查询外部状态并返回逐任务 `ReconcileDecision`：
  * `PendingBind` 且探针找到任务 → `RebindPending`（宿主按 `backend_session_id` 重新获取外部 ID）；若外部已完成且用户未取消 → `AdoptExternalCompletion`；若外部不存在 → `ClearStale`（`Orphaned`，不重复提交下载）。
  * `Bound` 且外部完成 → 未被用户取消时 `AdoptExternalCompletion`；用户已取消 → `Keep`/`user_cancelled`，不覆盖取消状态。
  * `Bound` 且外部消失 → `ClearStale`（`Orphaned`，不自动重新下载）；`Completed` / `Cancelled` / `Orphaned` 终态直接 `Keep`，不触发重复下载。
  * 未提供探针 → 全部 `Keep`/`no_probe`，避免无依据的破坏性对账。
* 迟到/重复回调：`observe_external_completion` 对已完成返回 `duplicate_callback`、对用户取消返回 `cancelled_by_user`、对错误外部 ID 或代次返回 `external_id_mismatch` / `generation_mismatch`；旧代次的 `bind_external_id` / `update_user_intent` 返回 `stale_generation`，均不改变已提交状态。

## 验证

`libs/core/tests/unit/external_task_link_test.cpp` 7 项 GTest（`MOB-003` 标签）覆盖：

1. 提交后未写回外部 ID 即退出：重开日志保留 `PendingBind`，探针找回后 `RebindPending` 并成功写回。
2. 写回前外部已完成：重启对账 `AdoptExternalCompletion` 一次且重复回调被拒。
3. 用户暂停意图跨重启保留，对账不自动恢复运行。
4. 用户取消后拒绝迟到写回与外部完成，对账不探测、不覆盖取消状态。
5. 外部任务消失标记 `Orphaned`，不重复提交下载，后续完成回调被忽略。
6. 旧代次、错误外部 ID 与重复完成回调全部幂等拒绝。
7. 撕裂尾行被截断，健康记录存活且新记录可继续追加并在再次重启后读回。

实测 Windows MSVC Ninja Release：`MOB-003` 7/7，连同 `MOB-002` 6/6、`MED-001..MED-012` 93 项、`SDK-001`/`SDK-010` 5 项共 111/111 通过；`falcon_core_tests` 505/505 通过。

## 诚实边界

本项交付的是持久化关联与对账决策原语；真实 Android/iOS/HarmonyOS 系统任务 ID 的获取、系统完成回调接线与真实输出文件发布分别属 MOB-007、MOB-014～016 与 MOB-004 范围。宿主必须自行保证 `bind_external_id` 返回的外部 ID 与实际系统任务一一对应，并在 `ClearStale` 后依据本地输出与用户意图决定是否重新发起新任务（不得直接复现旧代次）。
