# 多实例配置隔离（SDK-011）

## 1. 隔离契约

同一个进程内允许并存多个 `DownloadEngine` 实例，每个实例独立持有：

* `EngineConfig`（`node_id`、并发/流预算、全局限速、日志级别、输出工厂、检查点 sink）；
* `CapabilityPolicy` / `SessionRoles`（可分别为实例配置只下载或全角色）；
* 调度器、任务管理器、事件分发器与连接资源。

修复了一处真实的跨实例状态泄漏：`DownloadEngine::Impl` 构造函数原先调用全局 `falcon::set_log_level(config_.log_level)`，导致后创建实例的日志级别覆盖进程全局设置并影响其他实例。现改为实例级配置：新增 `DownloadEngine::set_log_level(int)` 仅更新本实例 `config_.log_level`，构造与析构均不触碰进程级 logger。`set_max_concurrent_tasks()` 与 `set_global_speed_limit()` 同步更新本实例 `config_` 快照，保证热更新后 `config()` 与运行时一致。

## 2. 验证记录（2026-12-29）

`libs/core/tests/unit/multi_instance_isolation_test.cpp` 3 项：

1. 构造日志级别 1 与 5 的两个引擎，前后进程 `get_log_level()` 不变，各实例 `config()` 独立；
2. 实例 B 热更新并发数、限速、日志级别与全角色策略后销毁，实例 A 的 `config()`、`get_global_speed_limit()`、`capability_policy()` 与存活可用性均不变；
3. 对两个 `EngineConfig` 分别 `apply_instance_config()` 后构造引擎，配置不串扰。

`falcon_core_tests` 499/499；`SDK-010` 基线检查 clean（36 头/343 符号，新增 `set_log_level` 为纯追加）。
