# SDK 分层能力查询与任务准入（SDK-005）

公共接口：`<falcon/capability_query.hpp>`，实现位于 `libs/core/src/capability_query.cpp`。`DownloadEngine` 通过 `set_capability_policy()` / `query_capability()` 暴露同一权威，并在 `add_task()`、`add_task_as_id()`（以及经由它们的 `add_tasks()`）统一执行准入检查。

## 1. 逐层拒绝顺序

`CapabilityPolicy::query()` 按固定顺序评估，返回首个拒绝层及稳定 `reason_code`：

| 层（`CapabilityLayer`） | 依据 | 拒绝码 |
|---|---|---|
| `Build` | `InstanceConfigCapabilities`：编译启用的协议、SQLite 持久化、P2P、媒体 | `not_compiled`，URL 为空时 `invalid_url` |
| `InstancePolicy` | 实例禁用的能力集合，支持精确与前缀通配（`protocol:*`、`p2p.*`、`*`） | `policy_disabled` |
| `TaskAuthorization` | 可选的任务级授权集合（精确、前缀通配或 `*`） | `not_authorized` |
| `Effective` | 全部通过 | `allowed` |

能力标识采用 `"protocol:<scheme>"`（由 URL 或 `protocol_hint` 归一化推导）、`"p2p"`/`"p2p.announce"`、`"network.lan"`、`"media"`、`"persistence.sqlite"`、`"official_network"` 等。

## 2. 任务无法越权

任务创建统一调用 `CapabilityPolicy::authorize_task_url()`；被拒时抛出 `CapabilityDeniedException`，其 `decision()` 携带完整层次与原因码供 RPC/UI 显示。即使宿主为被禁用协议注册了 `ITransferProtocol` 处理器，或任务持有 `*` 授权，处于更外层（Build/InstancePolicy）的拒绝仍优先生效；只有移除或放宽策略后，同一已注册处理器才可接纳任务。

## 3. 验证记录（2026-12-29）

`libs/core/tests/unit/capability_query_test.cpp` 4 项测试：逐层拒绝优先级、URL/hint 协议归一、引擎在已注册处理器条件下仍拒绝并移除策略后放行、任务授权不能提升被禁用能力。`falcon_core_tests` 491/491 通过；`SDK-010` 基线更新为 35 个公共头、333 个符号并检查 clean；SDK/MOB/PLUGCAT/UI-RD 守卫连同新增单测共 26/26 通过。
