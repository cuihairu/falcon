# SDK-014 签名授权声明验证

## 目标与边界

在开放受管网络前，提供独立的签名授权声明验签组件，拒绝错误受众、过期/未生效、篡改、未知签发方与重放声明。实现位于 `<falcon/signed_grant.hpp>` 与 `libs/core/src/signed_grant.cpp`，只做本地密码学与声明裁决，不发起网络请求、不签发在线令牌、不自动启动 P2SP-S3-005。

## 契约

* `SignedGrantClaim` 包含 `issuer`、`subject`、`audience`、`scope`、`organization_id`、`nonce`、`issued_at_epoch`、`expires_at_epoch`；`SignedGrantDocument` 包含 `payload` 与 `signature_hex`。
* 规范载荷为 `V1|<hex(issuer)>|<hex(subject)>|<hex(audience)>|<hex(scope)>|<hex(organization_id)>|<hex(nonce)>|<16位十六进制 issued>|<16位十六进制 expires>`；文本字段十六进制编码避免分隔符注入，`encode_signed_grant_payload()` / `decode_signed_grant_payload()` 共用同一编解码。
* `GrantIssuerKey` 绑定签发方名称、32 字节原始 Ed25519 公钥（64 位十六进制）与密钥有效窗口；`SignedGrantVerifier::add_issuer()` 允许同一签发方多密钥轮换，拒绝非法公钥、倒置窗口与重复密钥。
* `verify(document, expected_audience, now_epoch, out, error)` 顺序执行：结构解码 → 查找当前窗口内的可信签发方密钥 → OpenSSL EVP Ed25519 真验签 → 精确受众匹配 → `issued_at <= now < expires_at` → 有效期不超过 `kMaxSignedGrantLifetimeSeconds`（30 天）→ `(issuer, nonce)` 重放检查。任一失败返回稳定错误码：`malformed_grant`、`missing_expected_audience`、`unknown_issuer`、`issuer_key_expired`、`signature_verification_failed`、`wrong_audience`、`grant_not_yet_valid`、`grant_expired`、`grant_lifetime_too_long`、`replayed_grant`。
* 重放集合按 `(issuer, nonce) -> expires_at_epoch` 记录；`prune_replay_nonces(now_epoch)` 或验签时惰性清理过期条目，过期后允许同 nonce 的新声明。
* `sign_signed_grant_payload()` / `verify_signed_grant_signature()` 仅在 `FALCON_USE_OPENSSL`（OpenSSL::Crypto 可用）下有效；无密码学后端时一律空签名/验签失败，严格 fail closed。

## 验证

`libs/core/tests/unit/signed_grant_test.cpp` 8 项 GTest（`SDK-014` 标签），使用 RFC 8032 §7.1 TEST 1 真实 Ed25519 密钥向量：

1. 真签名往返验签并回读全部声明字段。
2. 错误受众拒绝且正确受众随后仍可通过。
3. 未生效、边界过期与远过期声明拒绝。
4. 篡改载荷、篡改签名与未知签发方拒绝。
5. 畸形载荷、非法公钥、倒置密钥窗口、重复密钥与坏签名格式 fail closed。
6. 重放拒绝计数、过期 nonce 清理与同 nonce 新声明恢复。
7. 超长有效期拒绝与签发方密钥轮换窗口生效。
8. 缺失期望受众拒绝。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-001|SDK-010|SDK-013|SDK-014"` 21/21 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

组件验证声明签名与结构性约束，不解析 JWT/X.509 或在线证书状态，也不负责签发方身份发现、时钟同步或策略授权（ audiences/scope 的具体业务解释由宿主决定）。重放集合为进程内内存状态，多实例/多节点部署需外部持久化 nonce 去重；Ed25519 验签依赖 OpenSSL 构建能力，缺失时所有授权声明被拒绝。
