# 会话角色分离与只下载无监听（SDK-008）

公共接口：`<falcon/session_roles.hpp>`，实现位于 `libs/core/src/session_roles.cpp`。

## 1. 角色模型

`SessionRoles` 将四个网络角色拆为独立开关：

| 角色 | 能力标识 | 关闭时的策略效果 | 是否需要监听 |
|---|---|---|---|
| `discovery` | `p2p.discovery` | `InstancePolicy` 拒绝发现 | 是 |
| `download` | `role.download`（及 `protocol:*`） | `InstancePolicy` 拒绝所有协议任务准入 | 否 |
| `announce` | `p2p.announce` | `InstancePolicy` 拒绝公告 | 是 |
| `upload` | `p2p.upload` | `InstancePolicy` 拒绝上传 | 是 |

`session_role_listening_required(roles)` 在 `discovery || announce || upload` 时为真；仅 `download=true` 时恒为假。`validate_session_roles()` 校验构建能力：发现/公告/上传需要 `p2p_enabled`，下载需要至少一种已编译协议。`make_session_role_policy()` 返回 enforcing 这些开关的 `CapabilityPolicy`，可叠加 SDK-007 的 `CapabilityNetworkPolicy` 自有源白名单。

## 2. 只下载无监听的验证

`libs/protocols/tests/unit/sdk008_download_only_no_listener_test.cpp` 使用 `SessionRoles{false,true,false,false}` 与本机 `ScriptedHttpServer`：

* 通过 `GetExtendedTcpTable`（Windows IPv4/IPv6）或 `/proc/net/tcp{,6}` 匹配当前进程 fd（Linux）统计进程监听 socket 数；
* 在引擎构造、注册内置处理器、执行 8 KiB+19 字节真实 HTTP 下载前后对比监听 socket 数，要求增量恒为 0；
* 同时断言 `p2p.discovery` / `p2p.announce` / `p2p.upload` 能力均被 `InstancePolicy` 拒绝。

结合 `libs/core/tests/unit/session_roles_test.cpp` 的 3 项角色组合与构建能力校验，构成角色隔离的静态策略 + 运行时 OS 级证据。

## 3. 验证记录（2026-12-29）

* `SessionRolesTest.*` 3/3，`Sdk008DownloadOnlyTest.*` 1/1；
* `falcon_core_tests` 496/496；安装前缀公共头自包含编译通过；`SDK-010` 基线更新为 36 头/342 符号并检查 clean；
* SDK-001/006/007/008/010 相关 CTest 共 15/15 通过。
