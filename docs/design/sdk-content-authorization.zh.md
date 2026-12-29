# SDK-017 内容发现、读取、共享分别授权与取块校验

## 目标与边界

把受管网络的三个内容动作拆成互不替代的授权，并在数据服务取块入口统一校验声明、设备、作用域索引与字节区间。实现位于 `<falcon/content_authorization.hpp>` 与 `libs/core/src/content_authorization.cpp`，组合 SDK-014 真 Ed25519 验签、SDK-015 三元组作用域索引与 SDK-016 设备注册/注销，不实现实际网络取块或 P2SP-S3-005。

## 契约

* `ContentAccessAction` 为 `Discover` / `Read` / `Share`；每种动作对应独立受众 `content:discover` / `content:read` / `content:share` 与声明范围 `discover` / `read` / `share`。持有发现授权不能读取或共享，持有读取授权不能共享（受众层即拒绝 `wrong_audience`）。
* `ContentGrant` 记录 `(TenantScope, content_id, action)` 的独立授权、摘要、有效期、`granted_by` 与 `revision`；`grant_action()` 拒绝重复或已撤销动作的重新授权，`revoke_action()` 记录原因与时间并立即移除该动作授权，不影响同内容其他动作。
* `authorize(document, request)` 返回 `ContentAccessDecision{allowed, reason_code, scope_key, content_id, action, grant_revision}`，按序校验：
  1. 作用域与请求身份合法；
  2. SDK-014 验签 + 受众匹配 +  nonce 重放防护；
  3. `claim.scope` 与动作一致（`action_scope_mismatch`）、`claim.subject == device_id`（`device_mismatch`）、`claim.organization_id == scope.tenant_id`（`tenant_mismatch`）；
  4. 设备在 SDK-016 已注册且未注销（`unknown_device` / `device_revoked`）；
  5. 对应动作存在有效本地授权且摘要一致（`action_not_granted` / `action_grant_expired` / `digest_mismatch`）；
  6. SDK-015 索引中本作用域存在该摘要与 `content_id` 的资源（`resource_not_found_in_scope`），非发现动作的 `total_size` 必须与索引大小一致（`resource_size_mismatch`）；
  7. 发现请求要求 `offset=0, length=0`；读/共享请求要求 `length>0`、`offset<total_size` 且 `length<=total_size-offset`，避免整数溢出（`invalid_chunk_range`）。
* 所有拒绝均返回明确 `reason_code`，不放行任何越权、过期、重放、跨作用域或越界请求。

## 验证

`libs/core/tests/unit/content_authorization_test.cpp` 9 项 GTest（`SDK-017` 标签），使用 RFC 8032 §7.1 TEST 1 真实 Ed25519 向量：

1. 合法读取授权放行范围内取块并回读授权修订号。
2. 发现/读取/共享三类受众互不通用，各自动作可放行。
3. 撤销读取动作不影响共享且禁止重新授予该动作。
4. 设备注销立即阻断取块。
5. 跨作用域相同摘要返回 `resource_not_found_in_scope`，不泄露命中信息。
6. 零长度、越界、长度溢出与索引大小不符均被拒绝。
7. 声明过期、签名篡改与动作授权过期分别拒绝。
8. 重放、声明范围篡改、错设备与错租户拒绝。
9. 摘要、内容 ID 与作用域校验。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-001|SDK-010|SDK-013|SDK-014|SDK-015|SDK-016|SDK-017"` 44/44 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

本组件是数据服务准入闸门原语，不执行 socket 取块、不缓存数据、不持久化本地授权账本；真实数据服务需将 `authorize()` 挂在实际取块与公告路径上，并由宿主负责授权账本的持久化与分发。发现动作仅授权元数据/来源查询，不代表可取块。
