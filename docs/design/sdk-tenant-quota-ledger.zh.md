# SDK-021 设备、流量与并发配额及租户隔离

## 目标与边界

为多租户 SDK 部署提供进程内配额记录与超限拒绝原语，按精确 `(tenant, app, swarm)` 作用域分别统计设备数、时间窗内累计流量与并发任务数；任何超限额或非法请求均 fail closed 且零状态变更，并留下有序审计事件。实现位于 `<falcon/tenant_quota_ledger.hpp>` 与 `libs/core/src/tenant_quota_ledger.cpp`，复用 SDK-015 `TenantScope` / `valid_tenant_scope()` / `encode_tenant_scope()`，并以追加式 FNV-1a 校验日志在重启后重建设备、在途任务与窗口流量。配额策略由宿主在每次启动时调用 `set_policy()` 配置，不随日志持久化，避免旧策略绕过当前管理配置。

## 契约

* `TenantQuotaPolicy{tenant_id, max_devices, max_bytes_per_window, window_seconds, max_concurrent_tasks}` 四项上限与窗口长度均须大于 0，否则 `invalid_quota_policy`；`has_policy(tenant_id)` 查询策略是否存在。
* `register_device(scope, device_id, now_epoch)`：要求作用域合法、租户策略存在、设备 ID 非空；同一作用域内重复注册返回 `device_already_registered`，达到 `max_devices` 返回 `device_quota_exceeded`。`unregister_device()` 在设备不存在时返回 `device_not_registered`，设备仍有活动任务时返回 `device_has_active_tasks`。
* `reserve(TenantQuotaRequest)` 校验顺序：`invalid_scope` → `policy_not_found` → `invalid_device_id` → `invalid_task_id` → `device_not_registered` → 窗口滚动 → `task_already_active` → `concurrency_quota_exceeded` → `traffic_quota_exceeded`（使用减法防加法溢出）。通过后记入 `RESERVE` 日志、增加流量与并发，并返回当前用量。
* `release(scope, task_id, now_epoch)` 仅释放并发计数，时间窗内流量不回退；任务不在本作用域活动时返回 `task_not_active`。`snapshot(scope, now_epoch)` 只读计算当前窗口用量，`now_epoch >= window_start + window_seconds` 时流量视为 0，时钟回退不触发窗口重置。
* 作用域键由十六进制编码的 `(tenant_id, app_id, swarm_id)` 拼接，含 `|` 的 ID 不会伪造跨租户归属；不同租户即使使用相同 `app_id`、`swarm_id` 与 `device_id` 也完全隔离。
* 追加日志 `quota-ledger.journal` 行格式：`V1|<16位十六进制序列>|KIND|<hex(tenant)>|<hex(app)>|<hex(swarm)>|<hex(device)>|<hex(task)>|<16位十六进制字节>|<16位十六进制时间>|<16位十六进制FNV-1a校验>`。仅成功变更落盘，拒绝事件只进入 `events()` 内存审计序列；撕裂尾行被截断并按已提交记录重建。`torn_tail_bytes()` 报告截断字节数。

## 验证

`libs/core/tests/unit/tenant_quota_ledger_test.cpp` 8 项 GTest（`SDK-021` 标签）：

1. 策略字段不完整被拒。
2. 设备数上限、重复注册与注销后名额复用。
3. 时间窗流量上限、溢出安全、窗口滚动重置。
4. 并发上限、任务重复登记与释放后恢复。
5. 租户隔离与含分隔符 ID 的防伪造（同设备/同摘要跨租户不串用配额）。
6. 有活动任务的设备禁止注销。
7. 拒绝请求零副作用且产生对应审计事件。
8. 撕裂日志尾行截断、重启重建设备/流量/在途任务与后续释放注销。

实测 Windows MSVC Ninja Release：`ctest -L SDK-021` 8/8 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

配额账本为单进程本地原语，多节点/多实例全局配额聚合与跨机时钟同步由宿主与受管控制面负责；FNV-1a 校验防撕裂不防本地恶意篡改；流量按带内请求字节记账，不直接读取 socket 层计数。
