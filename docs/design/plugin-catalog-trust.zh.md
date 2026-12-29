# 插件目录信任根授权与轮换（PLUGCAT-004）

**2026-12-29 · 参考实现：`scripts/falcon_catalog_trust.py` · 基础：[目录 Schema v2](plugin-catalog-schema.zh.md)**

信任根策略叠加在 PLUGCAT-001 的目录 Ed25519 验签之后：先验签目录本身，再判断当前时刻 `(catalog_id, publisher.id, publisher.key_id, publisher.public_key)` 是否被离线可信根授权。同名发布者换用未授权密钥、或跨目录使用同名插件，均不会继承既有授权。过期或未知密钥一律显式拒绝，不静默放行。

## 1. 信任根文档（schema v1）

`root_public_key` 是宿主固定的根公钥，`signature` 为根私钥对去掉 `signature` 后的 canonical 字节的 Ed25519 签名；`keys` 是根授权的发布者密钥列表：

| 字段 | 约束 |
|---|---|
| `publisher_id` / `key_id` | `(publisher_id, key_id)` 唯一，`key_id` 形如 `ed25519:<name>` |
| `public_key` | 32 字节 raw hex，全局唯一 |
| `catalog_ids` | 授权的目录 ID 列表或 `["*"]`；未列出的目录不得使用该密钥 |
| `not_before` / `not_after` | ISO-8601 UTC 有效窗口，`not_before < not_after` |
| `status` | `active` 或 `revoked`；`revoked` 必须有落在有效期内的 `revoked_at` |
| `successor_key_id` | 可选；必须指向同发布者已存在的后继密钥 |

## 2. 决策顺序与拒绝码

`authorize_catalog(catalog, trust_root, now, offline=False, cache=None)` 按顺序返回首个拒绝原因：

1. `validate_trust_root`：版本、ID、唯一性、有效期、撤销时间、后继引用与根签名（`bad_trust_root_signature` 等）；
2. `bad_clock` / `clock_anomaly`：评估时钟非法，或落在全部根有效期窗口之外超过 1 天容差；
3. 离线模式：`offline_no_cache`、`cache_expired`（默认 7 天）、`invalid_offline_cache`、`cache_mismatch`；
4. `validate_catalog(..., verify_signature=True)`：`invalid_catalog:<first>`（目录签名无效直接拒绝）；
5. `catalog_future_timestamp` / `catalog_expired`：目录 `updated_at` 超前或超过默认 30 天新鲜度；
6. `untrusted_publisher` / `unauthorized_key` / `unauthorized_catalog`：发布者、密钥或目录不在根授权内；
7. `revoked_key` / `not_yet_valid` / `expired_key`：密钥状态或有效窗口拒绝；
8. 轮换检查 `rotation_gap` / `unknown_successor_key` / `rotation_expired` / `revoked_successor`：后继密钥必须在前驱到期前生效且自身未撤销/未过期。

离线缓存仅缓存「已验签目录 + 已验签信任根快照 + `cached_at`」；离线恢复时必须同时用**当前**信任根重新裁决，因此新根撤销的密钥与版本不会因旧缓存被绕过。`select_authorized_releases()` 在授权通过后调用 `select_releases()`，撤销版本仍被排除。

## 3. 验证与边界

`python3 scripts/falcon_catalog_trust.py self-test` 用 Node Ed25519 真签名构造夹具，验证 allow 6/6、forbid 13/13，并覆盖 CLI `cache` / `authorize --offline` 往返；CTest 注册为 `PLUGCAT-004.TrustRootSelfTest`。

覆盖场景：合法主密钥、轮换重叠期双密钥可用、轮换后继生效、离线有效缓存、伙伴目录仅在自身目录范围授权；拒绝同名发布者未授权密钥、未知发布者、跨目录同名插件、前驱撤销后旧密钥、离线缓存绕过撤销、目录过期、时钟异常、缓存过期、根签名篡改、轮换空档与撤销版本选择。

诚实边界：根公钥由宿主配置固定，本参考实现不定义根密钥的硬件保护或分发协议；系统时钟可信度依赖宿主时间源，窗口外的时钟异常按拒绝处理而非自动纠正。
