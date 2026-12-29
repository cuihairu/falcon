# SDK-016 设备注册与短期访问授权

## 目标与边界

在开放受管网络前，把 SDK-014 的签名授权声明绑定到已注册设备身份，支持短期访问、单调续期与即时注销。实现位于 `<falcon/device_authorization.hpp>` 与 `libs/core/src/device_authorization.cpp`，不签发令牌、不联网、不自动启动 P2SP-S3-005。

## 契约

* `DeviceRecord{device_id, tenant_id, app_id, credential_fingerprint, allowed_scopes, registered_at_epoch, status, revoked_at_epoch, revoke_reason}`；`register_device()` 要求身份、租户、应用、十六进制凭据指纹与非空允许范围，拒绝无操作者或重复 `device_id`。
* `DeviceAuthorization` 默认受众为 `device-access`，可注入 `GrantIssuerKey` 信任签发方。`authorize(document, now_epoch, out, error)` 先由 SDK-014 验签并检查受众、有效期与 nonce 重放，再逐项核对：
  * 设备已注册（`unknown_device`）且未注销（`device_revoked`）；
  * `claim.subject == device_id`、`claim.organization_id == tenant_id`（`tenant_mismatch`）；
  * `claim.issued_at_epoch >= device.registered_at_epoch`（`grant_before_registration`）；
  * `claim.scope` 属于该设备允许范围（`scope_not_allowed`）；
  * 声明有效期不超过 `kMaxDeviceAccessTtlSeconds = 3600`（`grant_ttl_too_long`）；
  * 续期须单调前进：新声明 `issued_at_epoch` 严格大于上次授权，或同秒但 nonce 不同（`stale_renewal`）；原声明重放由 SDK-014 nonce 守卫拒绝（`replayed_grant`）。
* `revoke_device()` 将设备置 `Revoked`、清空活动授权并记录原因；此后任何续期均返回 `device_revoked`，其他设备不受影响。
* 注册、首次授权、续期与注销均生成有序 `DeviceAccessEvent`（含 `sequence`、`actor`、`reason`、`timestamp_epoch`），可按 `device_id` 过滤。

## 验证

`libs/core/tests/unit/device_authorization_test.cpp` 7 项 GTest（`SDK-016` 标签），使用 RFC 8032 §7.1 TEST 1 真实 Ed25519 密钥向量：

1. 注册 + 短期授权返回完整 `DeviceAccessGrant` 与有序审计事件。
2. 续期更新范围与签发时间，旧声明重放拒绝。
3. 旧于当前授权的续期声明拒绝（`stale_renewal`）。
4. 注销即时清空授权并阻止携带新有效签名的续期，其他设备仍可用。
5. 错设备、错租户、越权范围与错受众分别拒绝。
6. 超长有效期与早于注册时间的声明拒绝。
7. 非法注册（非十六进制指纹、空范围、缺操作者、重复 ID）零副作用。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-001|SDK-010|SDK-013|SDK-014|SDK-015|SDK-016"` 35/35 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

设备凭据指纹由宿主生成与保管，本组件不实现设备密钥协商或硬件安全存储；审计事件为进程内内存序列，持久化与多节点同步属宿主职责。短期授权的连续性依赖宿主时钟单调性；密钥轮换依赖 SDK-014 的签发方多密钥窗口。
