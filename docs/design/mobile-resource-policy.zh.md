# MOB-008 网络、电量与资源状态注入策略

## 目标与边界

将注入式网络（仅 Wi-Fi、计费网络、漫游、离线）、电量与充电状态映射到核心已有的 `BandwidthBudget`、`DataFlowBudget` 与 `PendingWriteBudget`，复用统一调度与带宽、数据流、写入预算，并明确「约束恢复绝不自动启动用户暂停的任务」。实现位于 `<falcon/resource_policy.hpp>` 与 `libs/core/src/resource_policy.cpp`，不调用平台网络/电池 API，平台宿主注入 `ResourceState`。

## 契约

* `ResourceState` 包含 `NetworkState{available, wifi, metered, roaming}`、`PowerState{battery_percent, charging, low_power_mode}` 与 `now_ms`。
* `evaluate()` 返回 `ResourceDecision{allow_new_transfers, allow_continue_active, reason_code, rate_limit, max_flows, pending_write_limit}`：
  * 离线 / 禁止漫游 / 禁止计费网络：`allow_new_transfers=false`、`allow_continue_active=false`、预算上限 0，原因分别为 `offline` / `roaming_blocked` / `metered_blocked`。
  * 低电量（低电模式或未充电且低于阈值）：`allow_new_transfers=false` 但 `allow_continue_active=true`（已有任务保守完成），收紧至 `low_battery_rate`、`low_battery_flow_limit`、`low_battery_write_limit`，原因 `low_battery`。
  * Wi-Fi / 显式允许计费与漫游：允许新建与继续，按 `wifi_rate`/`metered_rate`、对应并发流与写入上限运行，原因为 `wifi_available` / `metered_allowed` / `cellular_allowed`。
* `apply(state, paused_candidates)`：若注入了 `BandwidthBudget` 则调用 `set_rate(decision.rate_limit)`；对候选中用户暂停的任务（以 MOB-007 `AppLifecycleController::is_user_paused` 为准，未注入生命周期控制器时保守视作全部用户暂停）只返回 `kept_paused`，`resumed` 始终为空——资源恢复仅放宽预算，不触发任务启动。

## 验证

`libs/core/tests/unit/resource_policy_test.cpp` 7 项 GTest（`MOB-008` 标签）覆盖：

1. Wi-Fi 放行并拦截计费、漫游与离线状态，返回明确原因与零预算上限。
2. 低电量与恢复充电切换更新 `BandwidthBudget::rate()`、并发流与写入上限；低电模式同样触发低电量策略。
3. 网络恢复后用户暂停任务（MOB-007 + MOB-005 持久化记录）保持 `user_paused=true` 与 `Paused`，不自动启动。
4. 依据策略决策构造的真实 `DataFlowBudget` / `PendingWriteBudget` 在低电量下限制 1 流/1 KiB，恢复后放行 3 流/4 KiB。
5. 显式允许计费与漫游后按 `metered_rate` 与对应流上限放行。
6. 真实 `BandwidthBudget::try_consume` 随注入低电量与 Wi-Fi 速率变化。
7. 无生命周期控制器时所有暂停候选保守保持暂停。

实测 Windows MSVC Ninja Release：`MOB-008` 7/7，连同 `MOB-002..005`、`MOB-007`（32）、`MED-001..MED-012`（93）与 `SDK-001`/`SDK-010`（5）共 143/143 通过；`falcon_core_tests` 505/505 通过。

## 诚实边界

本项验证注入式策略与真实预算组件的联动；Android ConnectivityManager/BatteryManager、iOS NWPathMonitor/ProcessInfo 与 HarmonyOS 网络/电量订阅属 MOB-014～016 宿主接线范围。计费判定依赖宿主准确标注 `metered`，本组件不自行探测运营商或热点计费属性。
