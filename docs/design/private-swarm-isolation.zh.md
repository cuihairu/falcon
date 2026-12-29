# MED-023 私有 Swarm 多应用同摘要隔离

## 目标与边界

在私有 Swarm 中，即使两个应用在同一租户与同一 Swarm 内发布完全相同的内容摘要与分块摘要，也绝不互相看到来源、绝不复用彼此的公告或合并读取；来源公告与解析分别由 MED-001 分块可公告条件和 MED-007 精确身份授权闸门把关。实现位于 `<falcon/media/private_swarm_isolation.hpp>` 与 `libs/media/src/private_swarm_isolation.cpp`。本组件维护进程内公告账本与节点归属，不实现真实 Swarm RPC 传输或跨进程公告同步。

## 契约

* `PrivateSwarmScope{tenant_id, app_id, swarm_id}`、`PrivateSwarmChunkKey{content_digest_hex, chunk_sha256, content_version, chunk_index}`；`private_swarm_scope_key()` 与 `private_swarm_isolation_key()` 将每个字符串字段十六进制编码后拼接，数值字段 16 位十六进制定长，含 `|` 的 ID 不能伪造作用域或缓存键。
* `announce(scope, node_id, content_digest_hex, SwarmChunkAccess, now_epoch)` 依次校验字段完整、公告未过期、节点未在相同 `(tenant, swarm)` 绑定其他应用（`node_app_conflict`）、清单存在、MED-001 `may_announce_chunk()` 通过（已验证 + 已授权 + 未过期 + 清单摘要一致）、以及 MED-007 `check_share()` 通过（否则 `share_*`）；通过后记录到精确作用域和分块键下。
* `resolve(requester, chunk, now_epoch)` 仅在同一作用域的公告中查找未过期条目，并要求 MED-007 `check_read()` 对公告所属 `content_id` 放行，返回 `isolation_key`、来源节点与内容 ID；跨应用、跨租户、跨 Swarm 同摘要均返回 `no_scoped_source`，本作用域公告过期返回 `announcement_expired`，读取授权撤销返回 `read_*`。
* `revoke_node()` 仅移除指定作用域内该节点的公告及对应节点绑定，返回移除条数；`announcement_count()` 统计实际公告记录数。

## 验证

`libs/media/tests/unit/private_swarm_isolation_test.cpp` 8 项 GTest（`MED-023` 标签，媒体开启构建）：

1. 同租户同 Swarm 两应用同摘要各自解析到本应用来源且隔离键不同。
2. 同应用多节点共享已验证分块。
3. 公告必须满足 MED-001 可公告条件与 MED-007 分享授权。
4. 同一 `(tenant, swarm)` 内节点不可绑定到两个应用，跨 Swarm 可独立绑定。
5. 读取授权被撤销后解析被拒，跨应用无来源。
6. 作用域键与隔离键抗分隔符注入。
7. 公告过期与节点撤销移除来源。
8. 跨租户、跨 Swarm、跨应用同摘要永不泄露。

实测 Windows MSVC Ninja Release（`FALCON_ENABLE_MEDIA=ON`）：`ctest -L MED-023` 8/8；媒体标签联合 119/119 通过。

## 诚实边界

公告与节点绑定仅存在于当前 `PrivateSwarmIsolationGate` 实例内存；真实私有 Swarm 的发现、RPC 鉴权与跨机撤销广播需由宿主与 MED-008/009 Swarm 传输层接入。
