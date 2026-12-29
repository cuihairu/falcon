# SDK-019 托管与自建独立信任配置

## 目标与边界

把托管与自建部署的信任根、授权端点与目录锚点彻底分离，确保自建模式不访问官方端点且不信任托管控制面签发方。实现位于 `<falcon/trust_profile.hpp>` 与 `libs/core/src/trust_profile.cpp`，与 SDK-007 主机级官方网络阻断能力联动；不引入真实云控制面或在线证书查询。

## 契约

* `DeploymentMode{Hosted, SelfHosted}`；`sdk_official_endpoints()` 给出官方端点清单（`falcon.example` 及 `api/cdn/rendezvous/update.falcon.example`），`is_sdk_official_endpoint()` 做大小写、尾点归一化与子域匹配；`sdk_hosted_only_anchors()` 给出托管专用签发方/目录根集合。
* `TrustProfile{mode, profile_id, allowed_endpoints, trusted_issuers, trusted_catalog_roots, updated_at_epoch}`；`TrustProfileRegistry::register_profile()` 要求字段完整、端点非空且 `profile_id` 全局唯一，并按模式施加分离约束：
  * `SelfHosted`：禁止包含官方端点或其子域（`official_endpoint_in_self_hosted`），禁止信任托管专用锚点（`hosted_anchor_in_self_hosted`）；
  * `Hosted`：必须至少信任一个托管专用锚点（`hosted_profile_requires_hosted_anchor`）。
* `select()` 精确匹配 `(mode, profile_id)`，跨模式同名返回 `profile_mode_mismatch`；`authorize_endpoint()` / `authorize_issuer()` 对自建模式再次显式阻断官方端点与托管锚点，返回 `official_endpoint_blocked` / `hosted_anchor_in_self_hosted` / `endpoint_not_allowed` / `issuer_not_trusted`。
* `make_self_hosted_network_policy(profile)` 派生 SDK-007 `CapabilityNetworkPolicy{block_official_network=true, allowed_hosts=...}` 并二次过滤官方端点；与 `CapabilityPolicy::authorize_task_url()` 组合后，官方 URL 在协议处理器解析与 socket 创建前即以 `official_network_blocked` 拒绝。

## 验证

`libs/core/tests/unit/trust_profile_test.cpp` 7 项 GTest（`SDK-019` 标签）：

1. 托管与自建配置共存且跨模式选择被拒。
2. 自建端点放行、官方端点及子域/大小写变体一律 `official_endpoint_blocked`，未列主机拒绝。
3. 自建配置注册与查询阶段均拒绝托管签发方与目录根。
4. 托管配置强制托管锚点且拒绝重复 `profile_id`。
5. 空字段、空端点、空签发方与空目录根拒绝。
6. 派生自建网络策略经真实 `CapabilityPolicy::authorize_task_url()` 阻断官方与未列 URL，放行自有源。
7. 混入官方端点的配置在派生策略时仍被过滤。

实测 Windows MSVC Ninja Release：`ctest -L "SDK-001|SDK-010|SDK-013|SDK-014|SDK-015|SDK-016|SDK-017|SDK-018|SDK-019"` 60/60 通过，`falcon_core_tests` 505/505 通过。

## 诚实边界

官方端点与托管锚点清单为随SDK发布的静态基线，需要由发布流程维护；本组件不包含 DNS 重绑定防护或 TLS 证书固定（真实网络层需结合 SDK-007 与宿主 TLS 策略）。自建模式的本地目录信任根仍需由 PLUGCAT-004 信任根验签体系消费。
