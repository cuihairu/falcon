# 插件目录与发布条目 Schema（PLUGCAT-001）

**2026-12-29 · 参考实现：`scripts/falcon_plugin_catalog.py`**

本页定义可演进的签名插件目录 schema v2，供桌面远程 catalog 浏览、独立 updater 与 trust root 授权（PLUGCAT-002/003/004/005/006）共同消费。v1 的 [`MarketManifest`](../../libs/drives/include/falcon/drives/market_manifest.hpp) 继续覆盖本地离线清单；v2 在其基础上补齐 plugin type、唯一 ID、Falcon 版本范围、平台/架构、依赖、channel 与撤销策略，并明确未知关键字段处理。

## 1. Catalog 顶层字段

| 字段 | 类型 | 约束 |
|---|---|---|
| `schema_version` | int | 当前支持 `2`；不支持的版本直接拒绝，不猜测语义 |
| `catalog_id` | string | `[a-z0-9][a-z0-9._-]{2,63}`，目录唯一标识 |
| `channel` | enum | `stable` / `beta` / `nightly` |
| `updated_at` | string(ISO-8601) | 可选；仅作展示，不参与签名权威性判断 |
| `publisher` | object | `id`、`key_id`（`ed25519:<name>`）、`public_key`（32 字节 hex） |
| `critical_fields` | string[] | 本目录声明的关键字段集合；必须覆盖全部必需顶层字段 |
| `revocations` | object[] | `{release_id, reason, at}`；`release_id` 必须存在于 `releases` |
| `releases` | object[] | 发布条目数组 |
| `signature` | hex(128) | Ed25519 签名，覆盖除 `signature` 外 canonical 字节 |

**未知字段策略**：出现在 `critical_fields` 中但当前实现不认识的字段一律拒绝（`unknown_critical_field`），防止旧客户端静默忽略安全关键约束；未列入 `critical_fields` 的扩展字段允许忽略并给出 `ignored_extension_field` 警告。发布条目同样适用该策略。

## 2. Release 条目字段

| 字段 | 约束 |
|---|---|
| `release_id` | 非空且目录内唯一，建议 `<plugin_id>@<version>` |
| `plugin_type` | `drive` / `protocol` / `resource_browser` / `ui` |
| `plugin_id` | `[a-z0-9][a-z0-9._-]{2,63}`；与 `version` 组合唯一，允许同插件多版本并存 |
| `version` | `major.minor.patch` 语义版本 |
| `publisher_id` / `signing_key_id` | 必须与 catalog `publisher.id` / `publisher.key_id` 一致 |
| `abi_version` | 当前加载器 ABI `1`；其他值按不兼容拒绝 |
| `falcon_version_range` | 逗号分隔约束：`>=0.9.0,<2.0.0`（操作符 `>= <= > < =`） |
| `platforms` | 非空数组，取值 `windows-x86_64`、`windows-arm64`、`linux-x86_64`、`linux-arm64`、`macos-x86_64`、`macos-arm64` |
| `dependencies` | `[{plugin_id, version_range}]`，版本范围同上 |
| `permissions` | 已知权限集合：`network.http`、`network.lan`、`storage.read`、`storage.write`、`credentials.read`、`credentials.write`、`clipboard.read`、`daemon.rpc`；未知权限按 `unknown_critical_permission` 拒绝 |
| `license` | 非空 SPDX 标识 |
| `artifact` | `{url, length, sha256}`：`https://` URL（离线本地目录可显式允许 `file://`）、正整数 `length`、64 位小写 hex `sha256` |
| `channel` | `stable` / `beta` / `nightly` |
| `release_notes` | 字符串，可为空 |

## 3. Canonical 编码与签名

- 递归按 UTF-8 字节序排序对象键，数组保持顺序，紧凑分隔符 `,` / `:`，`ensure_ascii=False`，禁止浮点与 NaN/Infinity，无末尾换行。
- 签名消息为目录去掉 `signature` 字段后的 canonical UTF-8 字节；Ed25519 公钥为 32 字节 raw hex，签名为 64 字节 raw hex（128 hex）。
- 参考实现调用 Node 内置 `crypto` 完成 Ed25519 验签；C++ 侧可复用 `libs/drives/src/market_manifest.cpp` 的 `json_canonical` + `ed25519_verify_hex` 逻辑，canonical 定义保持一致。

## 4. 拒绝用例与选择语义

`python3 scripts/falcon_plugin_catalog.py self-test` 覆盖允许 3/3、拒绝 19/19：

- 不支持的 `schema_version`；
- 未知关键字段、字典序变化不影响 canonical 签名但篡改字段会导致验签失败；
- 未知关键权限、错误 plugin type、不兼容 ABI、错误版本范围、不支持平台；
- 重复 `release_id`、重复 `(plugin_id, version)`、发布者或签名密钥不匹配；
- 非 HTTPS artifact URL、非正长度、非法 SHA-256、缺失 license、指向不存在 release 的撤销记录；
- 签名格式错误、真实 Ed25519 签名往返与篡改后拒绝；
- 已撤销版本从 `select` 候选中排除。

`select --falcon-version <v> --platform <p> --abi-version <n> --channel <c>` 仅返回未撤销、通道/平台/ABI/Falcon 版本均兼容的条目，按语义版本降序排列。

## 5. 与后续任务的关系

- PLUGCAT-002：桌面浏览 `select` 结果并展示兼容原因、发布者、许可、权限与更新说明。
- PLUGCAT-003/006：updater 依据 `artifact.length` + `sha256` 在隔离区校验，失败保持活动版本。
- PLUGCAT-004：trust root 对 `publisher.id` / `key_id` 的授权与轮换、撤销在目录验签之后叠加；规则与自测见 [目录信任根授权](plugin-catalog-trust.zh.md)。
