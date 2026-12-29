# MOB-005 独立于 Daemon 的可选持久化与恢复

## 目标与边界

衔接 ARCH-013（恢复前注册监听器与依赖）、ARCH-014（停机等待事件与持久化完成）和 ARCH-024（共享检查点契约）。独立移动端宿主不嵌入 Daemon，却仍需要在内存或 SQLite 中持久化任务检查点与用户意图，并在异常退出重启后安全恢复。

实现：`<falcon/host_task_store.hpp>` / `libs/core/src/host_task_store.cpp` 提供 `IHostTaskStore`、`MemoryHostTaskStore` 与 `HostTaskRecovery`（零外部依赖）；`<falcon/sqlite_host_task_store.hpp>` / `libs/core/src/sqlite_host_task_store.cpp` 提供可选 `Falcon::host_sqlite_store` 目标，仅当 `FALCON_ENABLE_HOST_SQLITE=ON` 且存在 SQLite3 导入目标时构建（默认 OFF，保证 SDK-lite / 最小移动构建不引入 SQLite）。

## 契约

* `HostTaskRecord` 复用 `TaskCheckpointFields`（task_id、url、output_path、status、downloaded_bytes、total_bytes、speed、error_message、priority），并补充 `generation`、`revision`、`run_requested`、`user_paused` 与 `schema_version`（当前 v2）。`host_task_is_newer()` 使用 ARCH-024 的 `(generation, revision)` 单调比较拒绝旧回调。
* `HostTaskRecovery::recover(store, listener_ready, dependencies_ready, pending_operations, drain_timeout_ms)`：
  1. 监听器或依赖未就绪 → `ready=false` / `recovery_not_ready`，不加载不调度（ARCH-013）。
  2. 有在途执行/事件/持久化时轮询等待归零；超时 → `quiesced=false`、`unfinished_operations` 与 `quiescence_timeout`，不擅自恢复（ARCH-014）。
  3. 终态 `Completed` / `Failed` / `Cancelled` → `RestoreTerminal` / `MigratedTerminal`（`terminal_not_restarted`），绝不重启。
  4. `user_paused` 或 `Paused` → `ResumePaused`（`paused_intent_preserved`），用户暂停优先于旧活动检查点。
  5. 活动态且 `run_requested=true` → `Start`（`active_intent_resume`），携带已下载字节续传。
  6. 活动态但 `run_requested=false` → 降级状态为 `Paused` 并置 `user_paused=true`（ARCH-024 规则 2），返回 `ResumePaused`（`no_run_requested`），重启后不自动开始。
  7. v1 记录补齐 generation/revision/schema_version 与 paused 意图并落盘，不丢失检查点字节。
* `SqliteHostTaskStore`：WAL + `synchronous=FULL`；`load` 保留活动状态交给 `HostTaskRecovery` 裁决，仅对越界原始状态回退 `Pending`；`save` 在 `BEGIN IMMEDIATE` 事务内比较旧 `(generation, revision)` 拒绝 `stale_checkpoint`；`flush_durable()` 执行 `PRAGMA wal_checkpoint(TRUNCATE)`；v1 表在事务内 `ALTER TABLE` 补齐列、把旧 `status=3`（Paused）映射为 `user_paused=1` 并置 `PRAGMA user_version=2`，迁移备注为 `v1_to_v2`。

## 验证

* `libs/core/tests/unit/host_task_store_test.cpp` 7/7：活动意图带检查点字节续传、暂停与终态不重启、v1 记录迁移保留字节与暂停意图、无启动意图降级、监听器/依赖未就绪与停机排水超时、单调顺序拒绝旧检查点、删除与持久化刷新。
* `libs/core/tests/unit/sqlite_host_task_store_test.cpp` 4/4（启用 `FALCON_ENABLE_HOST_SQLITE=ON`）：真实 SQLite 文件重开一致、v1 表真实迁移到 v2 并保留暂停意图、旧检查点拒绝与终态不重启、删除与 WAL 刷新跨重开一致。
* 实测 Windows MSVC Ninja Release：`MOB-005` 11/11，连同 `MOB-002..MOB-004` 21、`MED-001..MED-012` 93 与 `SDK-001`/`SDK-010` 5 项共 130/130 通过；`falcon_core_tests` 505/505 通过。

## 诚实边界

本项提供的是独立宿主的持久化与恢复决策组件；真实 Android/iOS/HarmonyOS 进程生命周期回调、系统接管任务重启关联与平台私有存储加密由 MOB-007、MOB-014～016 接入。平台若要求加密数据库，需由宿主提供加密卷或 SQLCipher 兼容层，本组件未内置密钥管理。
