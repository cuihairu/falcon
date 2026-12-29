# SDK-020 开发者控制台：应用、成员与授权范围配置

## 状态与范围

**状态：本地离线配置核心库与审计日志已实现并验证；不是托管服务，不提供 Web 控制台或外部身份认证。**

`<falcon/developer_console.hpp>` 与 `libs/core/src/developer_console.cpp` 提供组织内应用、成员、角色与授权范围的可配置模型，把配置结果落到可重放的追加式日志，并产出与 `SDK-014` `SignedGrantClaim` 字段一致的授权规格。它把 `SDK-013`（应用注册/归属）、`SDK-014`（Ed25519 签名声明）、`SDK-017`（发现/读取/共享受众与范围）串成可管理的配置层。

## 1. 模型与角色

* `ConsoleScope`：`scope_id`、`audience`、`description`、`max_ttl_seconds`（不得超过 `kMaxSignedGrantLifetimeSeconds`）、`Active`/`Disabled`。
* `ConsoleApp`：`app_id`、`organization_id`、`display_name`、`allowed_scopes`、`status`、`created_at_epoch`。
* `ConsoleMember`：`member_id`、`organization_id`、`display_name`、`role`（`Owner`/`Admin`/`Viewer`）、`status`，以及 Viewer 的显式 `app_scopes`（`app_id -> {scope_id}`）。
* 一次性 `bootstrap()` 建立首个组织的首位 `Owner`；此后所有变更必须经同组织内 Active 成员发起。
* `Owner` 可管理本组织全部应用、成员、角色与范围；`Admin` 可管理应用与成员但不得创建/修改 `Owner`；`Viewer` 只能读配置，所有配置操作返回 `insufficient_role`。组织外操作一律 `cross_organization_denied`；最后一名 Active Owner 不可降级或禁用（`last_owner_protected`）。

## 2. 授权签发规格

`issue_grant_spec()` 按顺序校验：发起者 Active 且非 Viewer → 成员存在且 Active → 应用存在且 Active 且同组织 → 范围存在且 Active 且在 `app.allowed_scopes` 中 → 若成员为 Viewer 必须持有该 `(app, scope)` 显式授权 → `0 < ttl_seconds <= min(scope.max_ttl_seconds, kMaxSignedGrantLifetimeSeconds)`。成功后返回 `ConsoleGrantSpec{issuer=organization_id, subject=member_id, audience, scope, organization_id, ttl_seconds}`，可直接构造 `SDK-014` 声明载荷；**本模块不生成签名、不接触私钥**。停用应用、成员、范围或撤销 Viewer 授权后立即拒绝新签发。

## 3. 持久化与抗注入

日志 `developer-console.journal` 每行格式：

```text
V1|<16位十六进制序列>|<hex(kind)>|<hex(actor_org)>|<hex(actor)>|<hex(target_id)>|<hex(detail)>|<16位十六进制epoch>|<16位十六进制FNV-1a校验>
```

所有可变文本、ID 与列表先十六进制编码再以 `|` 拼接，防止含分隔符的标识符伪造作用域、组织或日志字段。每行以 FNV-1a 校验；重开时按序重放重建状态，撕裂尾行或校验失败即截断到有效前缀并报告 `torn_tail_bytes()`。详情字段按事件类型编码作用域、角色、状态与范围列表（列表先逗号连接再十六进制编码）。

## 4. 验证与诚实边界

`ctest -L SDK-020` **9/9 通过**：一次性 bootstrap 与角色层级、范围/应用配置校验、Viewer 显式授权与 `SDK-014` 声明载荷往返、TTL 上限、跨组织隔离、撤销与停用即时生效、最后 Owner 保护、含 `|` 标识符抗注入与重开、撕裂尾行截断与状态重建、审计事件按序重放。

诚实边界：

* 这是进程内配置核心与本地日志，不连接受管认证服务、不提供多节点一致性、不做密码学日志防篡改；真实签名与密钥托管由宿主按 `SDK-014` 负责。
* 未实现 Web UI；`Owner`/`Admin` 身份由宿主认证与会话层注入，本模块只按传入 `actor`/`actor_org` 执行授权判定。
