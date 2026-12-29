# SDK-015 按租户、应用和 Swarm 隔离节点与资源索引

## 目标与边界

落实 `docs/design/sdk-platform.zh.md` 第 3 节的隔离要求：服务端从验证后的身份取得租户、应用与 Swarm，索引和缓存按三元组隔离；即使同一摘要也不能跨域返回来源、节点或命中信息。实现位于 `<falcon/tenant_scoped_index.hpp>` 与 `libs/core/src/tenant_scoped_index.cpp`，纯内存结构，不发起网络请求，不自动启动 P2SP-S3-005。

## 契约

* `TenantScope{tenant_id, app_id, swarm_id}` 三字段均非空且长度不超过 256；`encode_tenant_scope()` 将每个字段十六进制编码后以 `|` 拼接，保证含分隔符的 ID 不会伪造出另一作用域；`same_tenant_scope()` 做精确三元组比较。
* `IndexedNode{node_id, endpoint, digest_hex, expires_at_epoch, revision}` 与 `IndexedResource{resource_id, content_id, digest_hex, size_bytes, revision}` 均按 `(scope_key, digest_hex)` 分桶存放。
* `register_node()` 拒绝非法作用域/节点、过期时间为 0 的节点，以及在同一 `node_id` 已绑定其他作用域时的 `node_scope_conflict`；同一作用域内更新摘要会迁移分桶。
* `publish_resource()` / `revoke_resource()` / `unregister_node()` 仅在本作用域生效；对只存在于其他作用域的 ID 返回 `unknown_node` / `unknown_resource`，不泄露跨域存在性。
* `query_nodes(scope, digest, now)` 仅返回该作用域且 `expires_at_epoch > now` 的节点；`query_resources(scope, digest)` 仅返回该作用域的资源；`hit()` 为两者非空的合取；`prune_expired_nodes(now)` 回收过期节点及索引绑定。
* `node_count()` / `resource_count()` 统计实际记录数而非分桶数。

## 验证

`libs/core/tests/unit/tenant_scoped_index_test.cpp` 7 项 GTest（`SDK-015` 标签）覆盖：

1. 四个仅差单一维度的作用域与一外部作用域发布同一 SHA-256 摘要，查询只返回本作用域节点与资源，外部作用域 `hit=false`。
2. 同一 `node_id` 跨作用域重绑被 `node_scope_conflict` 拒绝，原作用域不受影响。
3. 过期节点在到期瞬间被隐藏并按作用域清理，其他作用域长有效期节点保留。
4. 撤销/注销只影响本作用域，跨域注销/撤销返回 `unknown_*` 且不泄露存在性。
5. 非法作用域、非法节点与非法摘要拒绝且计数为零。
6. 含 `|` 的 ID 编码后不碰撞，无法伪造其他作用域。
7. 同作用域内摘要更新分桶迁移且记录数不重复增长。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-001|SDK-010|SDK-013|SDK-014|SDK-015"` 28/28 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

本组件是进程内权威索引原语，不持久化、不提供分布式一致性或跨进程同步；真实服务端需要从 SDK-014 验签声明与 SDK-013 应用归属取得 `TenantScope` 后再调用本索引（宿主接线范围）。`MED-023` 的多应用同摘要隔离可复用本组件，但仍需在私有 Swarm 真实链路验证。
