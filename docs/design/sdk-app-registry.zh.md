# SDK-013 应用注册、停用与组织归属变更审计

## 目标与边界

为开放受管网络做好应用身份治理准备：维护权威的 `app_id -> organization_id` 映射与停用状态，并把注册、停用、恢复、组织归属变更写成追加式、带校验的审计日志。实现位于 `<falcon/sdk_app_registry.hpp>` 与 `libs/core/src/sdk_app_registry.cpp`，不连接任何网络服务、不引入数据库或平台身份服务，不自动启动 P2SP-S3-005。

## 契约

* `SdkAppRecord{app_id, organization_id, display_name, status, revision, updated_at_epoch}`；`SdkAppStatus` 为 `Active` / `Disabled`。
* `SdkAppAuditEvent{sequence, app_id, kind, from_organization_id, to_organization_id, actor, reason, timestamp_epoch, revision, initial_status}`；`SdkAppEventKind` 为 `Registered` / `Disabled` / `Reenabled` / `OrganizationChanged`，`sdk_app_event_kind_name()` 提供稳定名称。
* `register_app()` 要求 `app_id`、`organization_id`、`actor` 非空且 `app_id` 未注册；保留初始 `status`（可注册即停用）与 `display_name`（存入事件 `reason`），写入 `revision=1` 与调用方时间戳。
* `set_disabled()` / `change_organization()` 要求应用存在、`actor` 非空且状态确实发生变化；组织归属变更仅在 `Active` 状态允许，事件同时记录 `from_organization_id`、`to_organization_id`、`actor`、`reason` 与递增 `revision`。所有非法操作返回明确错误码且不写日志、不改状态。
* `active_in_organization(app_id, organization_id)` 同时校验 `Active` 状态与精确组织归属；`audit_events(app_id = {})` 可按应用过滤或返回完整有序历史。
* 日志行格式：`V1|<16位十六进制序列>|<hex(app_id)>|<kind>|<hex(from_org)>|<hex(to_org)>|<hex(actor)>|<hex(reason)>|<16位十六进制时间戳>|<16位十六进制revision>|<0|1初始状态>|<16位十六进制FNV-1a校验>`。所有文本字段十六进制编码以避免分隔符注入；追加写入后 `flush()`。
* 加载时按行验算 FNV-1a、检查 `sequence` 连续且等于已回放事件数 + 1；遇到空行、校验不符、字段损坏或序列跳变即截断撕裂尾行（可通过 `torn_tail_bytes()` 观测），仅以已提交事件重放重建状态，随后允许继续追加新事件。

## 验证

`libs/core/tests/unit/sdk_app_registry_test.cpp` 8 项 GTest（`SDK-013` 标签）覆盖：

1. 注册生成可追踪事件并校验组织归属、`revision`、操作者、时间戳与事件名。
2. 停用与恢复生成有序事件，保留原因与递增 `revision`。
3. 组织归属变更记录 `from`/`to`、操作者与原因，旧组织立即失效。
4. 非法操作（空身份、缺操作者、重复注册、未知应用、无状态变化、停用态变更组织）不产生状态或审计变更。
5. 追加日志重开后状态与完整历史不丢失。
6. 撕裂尾行被截断并从已提交事件一致重放，后续追加序列连续。
7. 注册即停用状态跨重开保留，恢复后可正常启用。
8. 16 位十六进制错误校验和被拒绝，先前事件保持有效且可继续追加。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-013"` 8/8 通过，按标签联合 `SDK-013|SDK-001|SDK-010` 13/13 通过，`falcon_core_tests` 通过。

## 诚实边界

审计完整性基于本地追加日志与 FNV-1a 非密码学校验，用于崩溃/撕裂检测，不防篡改，也不提供跨节点共识或签名；操作者字符串由宿主鉴权后传入，本组件不校验真实身份或授权策略（属 SDK-014/016/020 范围）。组织归属变更不自动撤销已发放的任务或设备凭据（属 SDK-018 范围）。
