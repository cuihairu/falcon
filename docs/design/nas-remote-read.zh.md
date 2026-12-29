# MED-022 NAS 远程读取：断线恢复与权限收回

## 状态与范围

**状态：NAS 远程读取监督层已实现并验证；真实 SMB/WebDAV/HTTP Range 传输与真实 NAS 设备验收属宿主与真机范围。**

`<falcon/media/nas_remote_reader.hpp>` 与 `libs/media/src/nas_remote_reader.cpp` 在注入的 `IByteSource`（NAS HTTP Range、WebDAV 或 SMB 适配）之上增加每次读取的授权检查、有界断线重连与版本一致性校验，并在权限撤销后立即 fail closed，不继续访问上游或返回已读缓存字节。

## 1. 读取与恢复语义

* `NasConnectionConfig` 绑定 `nas_id`、`content_id`、`MediaIdentity`、`content_version`、`total_size`、`max_reconnect_attempts`。每次 `read_at()` 先校验授权与无溢出区间，再向上游发起带单调递增 `generation` 与 `expected_version` 的请求。
* 上游返回 `Timeout` 或 `Unavailable` 时进入 `Disconnected`，按 `reconnect` 回调与 `max_reconnect_attempts` 有界重试同一 `offset`（不从错误偏移续读）；重连成功且读取成功后更新 `last_verified_offset`。超出预算返回 `disconnect_exhausted`，拒绝重连返回 `reconnect_rejected`，均不伪造成功字节。
* `observed_version` 与配置版本不一致时返回 `VersionChanged` / `content_version_changed`，零字节写入；上游返回超过 `max_bytes` 时返回 `upstream_overrun`。

## 2. 权限收回与取消

* 每次读取前调用 `MediaAccessRegistry::check_read()`；若授权不存在、过期或身份不匹配，立即转换会话为 `Revoked`，调用 `upstream.cancel_pending_reads()`，返回 `permission_no_matching_grant` / `permission_expired_grant` / `permission_no_read_grant` 等稳定错误码，且**不发起任何上游请求**。
* 会话进入 `Revoked` 后，所有后续读取直接返回 `permission_revoked`、`bytes_read=0`，上游调用计数保持不变；显式 `revoke()` 或 `revoke_all_for_account()` 同样即时生效。

## 3. 验证与诚实边界

`ctest -L MED-022` **8/8 通过**（授权读取与已验证偏移、瞬时断线重试恢复、持续断线有界耗尽、拒绝重连、撤销后零上游调用与待读取消、按账号批量撤销、版本变更与越界拒绝、显式撤销）。媒体联合标签回归 130/130 通过（同时修复了 `MED-013` 并发失败共享用例在并行负载下的同步等待窗口）。

诚实边界：

* 本模块不实现 SMB/WebDAV 协议栈、TLS、凭据存储或真实网络断线探测；它编排宿主注入的 `IByteSource` 与授权注册表。
* 断线恢复从同一偏移重试而不做跨版本自动合并；真实 NAS 权限收回的端到端时效还取决于宿主凭据刷新与 NAS 服务端会话失效。
