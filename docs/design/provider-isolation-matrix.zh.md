# PLUGCAT-009 不完全信任 native provider 的进程外 host/IPC 与 sandbox 矩阵

## 状态与诚实边界

**状态：进程外 host/IPC 边界、宿主侧文件/网络白名单、超时/崩溃恢复与资源上限已实现并验证；三平台 OS 级 sandbox 均未启用或未验证，一律标记为 `Unsupported`，不得声明任何平台支持 sandbox。**

本任务针对 `PLUGCAT-007`（传输协议）与 `PLUGCAT-008`（资源浏览器）动态 provider 的同进程风险，提供可独立验证的进程外监督边界参考实现：`<falcon/provider_isolation.hpp>` 与 `libs/core/src/provider_isolation.cpp`。它不是 OS 沙箱，也不替代真实进程隔离强化。

## 1. 平台 sandbox 矩阵

| 平台 | OS 级 sandbox | 进程外 IPC | 文件范围 | 网络出口 | 超时终止 | 崩溃重启 | IPC 资源上限 | 原因 |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Windows x86_64 | `Unsupported` | 已验证 | 宿主强制 | 宿主强制 | 已验证 | 已验证 | 已验证 | AppContainer / Job Object 未启用或未验证 |
| Linux x86_64 | `Unsupported` | 设计提供（待本机验证） | 宿主强制 | 宿主强制 | 设计提供 | 设计提供 | 设计提供 | seccomp / namespace 未启用或未验证 |
| macOS | `Unsupported` | 设计提供（待本机验证） | 宿主强制 | 宿主强制 | 设计提供 | 设计提供 | 设计提供 | Seatbelt 未启用或未验证 |

`SandboxCapability::support` 仅在存在**已启用且已验证**的 OS 级沙箱时允许为 `Verified`；当前 `sandbox_matrix()` 与 `current_platform_capability()` 对所有平台返回 `Unsupported`，`is_sandbox_supported()` 全部为 `false`。`resource_limits` 仅指 IPC 帧大小、在途请求数与超时/重启次数上限，**不代表 OS 级 CPU/内存/RSS 硬限制**。

## 2. IPC 帧协议与版本

固定 20 字节头，小端编码：`magic="FPI1"`、`version(u16)`、`kind(u8)`、`reserved(u8=0)`、`sequence(u32)`、`length(u32)`、`crc32(u32)`。CRC32（多项式 `0xEDB88320`）覆盖头字段 `[4..15]` 与载荷；解码校验 magic、reserved、长度、CRC32 与版本（当前 `1`）；不接受截断、超大或 CRC 不符的帧。请求与响应按 `sequence` 配对。

请求类型：`Ping`、`OpenFile`、`HttpGet`、`Crash`、`Sleep`、`Shutdown`；响应类型：`Pong`、`FileData`、`HttpData`、`Error`。事件与错误码不带凭据文本。

## 3. 宿主侧准入与资源上限

* **文件范围**：`allowed_file_roots` 白名单按 `/` 归一化并做路径段边界匹配，`/data-evil/a` 不能匹配 `/data`，`..` 遍历段一律拒绝；不匹配时返回 `file_scope_denied` 且不向子进程转发。子进程独立复核自己的根目录白名单。
* **网络出口**：`allowed_network_hosts` 解析 scheme/userinfo/port 后按主机名精确匹配，拒绝 `allowed.example.evil` 等后缀伪造；不匹配时返回 `network_egress_denied` 且不转发。子进程只接收宿主代理的请求，不直接持有长期凭据或 socket。
* **帧与并发**：`max_frame_bytes`、`max_in_flight` 限制单次消息尺寸与在途请求数，超限即拒绝且零转发； reader 线程对异常帧尺寸立即终止并报告 `invalid_frame_size`。
* **超时与崩溃恢复**：`timeout_ms` 到期或子进程管道断开时终止进程并回收句柄，按 `max_restarts` 有界重启，返回 `provider_timeout_restarted` / `provider_crashed_restarted`；超过预算返回 `provider_unavailable`，绝不无限重启。

## 4. 验证与诚实边界

本地 Windows x86_64（MSVC 14.51）验证：`ctest -L PLUGCAT-009` **8/8 通过**，覆盖帧编解码与篡改拒绝、白名单边界/前缀伪造/路径遍历、sandbox 矩阵不虚报、真实子进程文件与网络作用域强制、崩溃检测与重启、超时终止与重启、重启预算耗尽、超大帧拒绝零转发。

诚实边界：

* 子进程是同用户权限的独立进程，**没有 OS 级文件/网络强制隔离**；本实现证明的是宿主侧中介与监督协议，不是防恶意代码逃逸。
* 子进程失败或超时后重启可能丢失内存状态；宿主必须把 provider 视为无状态或按 IPC 协议重建状态。
* Linux/macOS 分支已提供 `fork`/`execv` 与 `pipe` 实现，但尚未在这些平台实机验证；真实 OS 沙箱、CPU/内存硬上限、权限撤销即时生效与跨平台 CI 证据仍待后续立项。
