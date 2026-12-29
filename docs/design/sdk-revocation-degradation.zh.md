# SDK-018 权限撤销与中断降级

## 目标与边界

在受管网络授权被撤销或通道中断时，明确拒绝托管取块与越权回源，同时保证用户自有源的独立下载不受影响。实现位于 `<falcon/revocation_degradation.hpp>` 与 `libs/core/src/revocation_degradation.cpp`，组合 SDK-013～017 的授权原语，不发起网络请求、不改变 SDK-002 统一下载契约。

## 契约

* `RevocationDegradationController` 持有 `ContentAuthorizationService` 与三类撤销账本（`Action` / `Device` / `Tenant`），撤销按 `epoch <= now_epoch` 生效；`revoke_action()` 与 `revoke_device()` 同步写入底层授权服务，保证即便持有新签发的有效声明，撤销仍优先拒绝（`authorization_revoked`）。
* `on_interruption(now_epoch)` 将托管通道置不可用并记录中断时间；期间所有托管取块返回 `managed_network_unavailable` 且 `allow_origin_fallback=false`。`on_restoration()` 仅恢复通道可用性，不绕过撤销或过期授权。
* `submit(intent)` 返回 `FetchDecision{allowed, channel, allow_origin_fallback, standalone_preserved, reason_code}`：
  * `intent.managed=true`：依次检查托管通道可用、撤销账本、SDK-017 `authorize()`、显式允许的回源主机白名单（大小写不敏感精确匹配）。任一失败即 `channel=Denied`、`allow_origin_fallback=false`，绝不越权回源；全部通过才 `channel=Managed` 且允许白名单内回源。
  * `intent.managed=false`：仅当 `self_owned_source=true` 且主机位于独立下载白名单时返回 `channel=Standalone`；不查询托管授权、不查撤销账本，且与托管中断无关。否则返回 `standalone_requires_self_owned_source` / `standalone_host_not_allowed`。
* `fetch_channel_name()` 提供稳定通道名称。

## 验证

`libs/core/tests/unit/revocation_degradation_test.cpp` 9 项 GTest（`SDK-018` 标签），使用 RFC 8032 §7.1 TEST 1 真实 Ed25519 向量：

1. 有效托管授权放行白名单回源。
2. 动作撤销拒绝托管取块与回源。
3. 设备/租户撤销拒绝托管取块。
4. 撤销优先于撤销后新签发的有效声明。
5. 中断暂停托管通道且不允许回源，独立下载继续；恢复后新授权托管取块通过。
6. 声明范围错误与坏签名均拒绝且不允许回源。
7. 未列入白名单的回源主机拒绝。
8. 独立下载强制自有源与白名单主机。
9. 全部托管撤销与中断同时发生时，自有源独立下载仍可用。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-001|SDK-010|SDK-013|SDK-014|SDK-015|SDK-016|SDK-017|SDK-018"` 53/53 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

撤销账本为进程内内存状态，多实例/多节点部署需由宿主持久化并广播撤销事件；主机白名单由宿主配置（与 SDK-007 官方端点阻断策略一致）。本组件裁决准入，不直接控制 socket 连接，真实网络层需将 `allow_origin_fallback` 作为回源硬闸门。
