# Falcon RPC 类型契约设计

## Falcon 原生 JSON-RPC

任务由 Falcon 自行执行。HTTP 与 WebSocket 共用同一套方法，浏览器扩展、桌面 RPC 客户端、MCP 和 Web 控制台都使用 Falcon 方法。认证通过后调用已移除的 aria2.* 方法返回 -32601，不提供兼容别名。

| 命名空间 | 操作 |
|---|---|
| falcon.task | create、get、pause、resume、cancel、setPriority、pauseAll、resumeAll、active、waiting、stopped、files、sources、options |
| falcon.daemon | version、session、stats、options、configure、shutdown |
| falcon.history | clear、remove |

状态通知为 falcon.task.started、falcon.task.paused、falcon.task.completed、falcon.task.failed 和 falcon.task.cancelled，进度使用 falcon.onProgress。完整清单由 system.listMethods 提供。

[分发器](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp)将请求转为[应用命令](../../apps/daemon/src/application/download_task_service.cpp)。进程内调用与 daemon 复用同一套选源、调度、断点与提交逻辑。任务持久化由 daemon 负责，无额外的保存会话调用。

这是 [架构审查](architecture-review.md) 的实施建议。首批覆盖 daemon 的 HTTP 与 WebSocket JSON-RPC。下文 C++ 类型是拟议接口，字段仅列出能说明边界的子集。实施进度见根目录 `todo.md`。

## 现有代码中容易出错的边界

| 位置（相对仓库根目录） | 现状 | 迁移目标 |
| --- | --- | --- |
| `libs/common/src/{json_rpc_client,websocket_rpc_client}.cpp` | 两套客户端分别拼方法名和位置参数，查询返回 JSON | 同一方法共用一份参数与结果编解码 |
| `apps/desktop/src/services/download_backend.cpp` 的 `options_to_rpc` | 桌面端拼键名、转数字字符串，还决定连接数上限 | 后端适配器决定取值，共享编码器决定报文格式 |
| `apps/daemon/src/rpc/json_rpc_server_dispatch.cpp` 的 `falcon.task.create` | 检查 URI 数组非空后直接取首项为字符串 | 在调用引擎前检查元素类型，参数错误返回 `-32602` |
| `apps/daemon/src/rpc/json_rpc_server_dispatch.cpp` 与 MCP 翻译层 | 方法结果由 `RpcDispatchOutcome = variant<json, RpcDispatchFailure>` 显式标记；服务回调不再把失败塞进 JSON 的 `error` 字段 | HTTP JSON-RPC、multicall 和 MCP 共用成功/失败分支；成功 JSON 可包含同名业务字段 |
| `libs/common/include/rpc/rpc_snapshots.hpp` | `TaskSnapshot` 同时服务进程内和远端后端 | 保留 UI 快照，由适配器将远端结果映射到快照 |

## 一个方法绑定一组类型

建议把与传输无关的方法声明放在 `libs/common/include/rpc/contracts/`，按任务、设备、传输等业务分文件。C++17 可用以下形式表达调用约束。

```cpp
struct RequestId { std::variant<std::int64_t, std::string> value; };
struct Gid { std::string hex; };
struct AddUriOptions {
    std::optional<std::string> directory;
    std::optional<std::string> filename;
    std::optional<std::uint32_t> max_connections_per_server;
    std::optional<std::uint64_t> speed_limit_bytes_per_sec;
};
struct AddUriParams {
    std::vector<std::string> uris;
    std::optional<AddUriOptions> options;
};
struct TellStatusParams { Gid gid; };
struct TaskStatusDto {
    Gid gid;
    std::string status;
    std::uint64_t total_bytes;
    std::uint64_t completed_bytes;
    std::uint64_t speed_bytes_per_sec;
    std::optional<std::uint64_t> num_seeders;
};
struct AddUri {
    static constexpr std::string_view name = "falcon.task.create";
    using Params = AddUriParams;
    using Result = Gid;
};
struct TellStatus {
    static constexpr std::string_view name = "falcon.task.get";
    using Params = TellStatusParams;
    using Result = TaskStatusDto;
};
enum class ErrorKind { Transport, Decode, Protocol, Business };
struct RpcFailure {
    ErrorKind kind;
    std::optional<int> code;
    std::string message;
};
template<class T> using RpcResult = std::variant<T, RpcFailure>;
template<class Method>
RpcResult<typename Method::Result> invoke(const typename Method::Params& params);
```

调用方写 `invoke<TellStatus>(TellStatusParams{gid})`，返回类型由方法确定。把 `AddUriParams` 传给该方法应在编译期失败。外部输入仍须运行时校验。实际接口应通过校验工厂构造 GID，并将已知任务状态解析为枚举，保留未知状态原文供诊断。

### 标识符和消息边界

- `RequestId` 用于匹配请求和响应，字符串 `"7"` 与整数 `7` 分开匹配。无 ID 的通知走单独接口。错误响应中的显式 `null` 由报文层表示，不能当作通知或 ID 0。
- `Gid` 是协议中的任务标识。沿用 daemon 输入规则，允许可选的 `0x` 或 `0X` 前缀及 1 至 16 位十六进制数字。daemon 输出补齐到 16 位。集中复用现有范围校验，转换为引擎 `TaskId` 时检查溢出。
- 认证参数由客户端报文层前置，服务端完成现有鉴权和设备授权后再解码业务参数。方法类型不携带 token。连接、超时和请求匹配由传输层负责。
- JSON 集中在报文层和方法编解码器。原有通用 `call` 可供扩展方法和旧调用方使用。已迁移的业务代码只接收类型化结果。

## 两个方法的报文示例

### 添加任务

```json
{"jsonrpc":"2.0","id":7,"method":"falcon.task.create","params":[["https://example.org/file"],{"out":"file","max-connection-per-server":"4","max-download-limit":"0"}]}
```

```json
{"jsonrpc":"2.0","id":7,"result":"000000000000002a"}
```

外层数组表示位置参数，第一项是非空 URI 数组。当前 daemon 仅取第一条 URI，保留这一行为。第二项可省略。省略限速表示使用默认值，显式 `"0"` 表示不限速。共享编码器负责十进制字符串转换，解码器沿用既有可接受形式并检查范围。迁移前登记其余选项，包括 `header` 的单字符串和数组两种输入，防止精简示例被当成完整字段表。

### 查询任务

```json
{"jsonrpc":"2.0","id":"q1","method":"falcon.task.get","params":["000000000000002a"]}
```

以下成功示例只展示部分字段。

```json
{"jsonrpc":"2.0","id":"q1","result":{"gid":"000000000000002a","status":"active","totalLength":"4096","completedLength":"1024","downloadSpeed":"512","numSeeders":"0"}}
```

| 报文字段 | 解码后含义 | 兼容要求 |
| --- | --- | --- |
| `totalLength`、`completedLength` | 无符号 64 位字节数 | 十进制解析，不经浮点数，拒绝负数和溢出 |
| `downloadSpeed` | 字节每秒 | 区分格式错误与真实零速 |
| `numSeeders` | 可选节点数 | 缺失为未知，`"0"` 为已知零 |
| `completedAt` | 可选 Unix 时间戳，单位为秒 | 旧版缺失时不显示完成时间 |
| `status` | 协议状态 | 在适配器中映射到引擎状态，未知值不得显示为已完成 |

活动任务和历史记录应使用同一结果编码器。保留现有文件、做种、优先级和校验字段。旧端缺少扩展字段时沿用快照缺省语义，新增未知字段可忽略。

整文件校验使用可选扩展字段组：`verificationStatus` 取 `in_progress`、`passed`、`failed`；`verificationAlgorithm` 与 `verificationExpected` 在组发布时提供；`verificationCalculated` 只在终态提供。协议层在哈希计算开始前发布 `in_progress`，结束后发布 `passed`/`failed`，校验异常以 `failed` 收口。无整文件校验的协议和旧 daemon 仍可省略整组字段，旧客户端忽略未知扩展字段。

## 失败和通知

```json
{"jsonrpc":"2.0","id":"q1","error":{"code":2,"message":"Task not found"}}
```

每个响应只含 `result` 或 `error` 之一。两者同时存在或都缺失属于解码失败。业务结果内部的 `error` 键不改变外层分支。服务端方法直接返回成功值或显式失败，由统一出口封装响应。daemon 侧类型定义在 `apps/daemon/src/rpc/rpc_dispatch_result.hpp`；JSON-RPC 外层把失败映射为 `error` 信封，MCP 把同一失败映射为 `result.isError`。目录浏览、配对、设备连接、传输、swarm 开关和对端配对/传输帧泵均使用此类型。配对交换进入失败终态时返回显式 RPC 失败，`pairStatus` 仍暴露已记录的状态和原因；成功服务载荷中的 `error` 字段只作为业务数据保留。

| 场景 | 分类 | 对外处理 |
| --- | --- | --- |
| 连接超时、断开 | Transport | 保留本地原因，旧接口沿用传输错误码约定 |
| 收到非法结果或数值溢出 | Decode | 标出方法和字段路径，避免返回伪造的零值 |
| 参数类型错误 | Protocol | 服务端返回 `-32602`，不调用引擎 |
| 任务不存在 | Business | 透传 daemon 的错误码 `2` 和消息 |

保留旧 `JsonRpcError` 适配入口。远端可选的 `error.data` 由报文层保留，已知结构按方法解码。错误分类依据产生位置和方法约定，避免仅凭错误码正负推断来源。

WebSocket 的 `falcon.onProgress` 是 Falcon 扩展通知，JSON-RPC 通知不带 `id`，`params` 为恰含一个对象的数组。对象字段登记如下：

| 字段 | 类型 | 含义和兼容行为 |
| --- | --- | --- |
| `gid` | string | 任务标识，必填 |
| `status` | string，可省略 | RPC 状态；任务已移除时服务端可省略 |
| `progress` | number | 已完成比例，范围 `[0, 1]` |
| `totalLength` | 十进制 string | 总字节数；字符串避免 JSON 数字在 JavaScript 等客户端的精度损失 |
| `completedLength` | 十进制 string | 已完成字节数，单位 byte |
| `downloadSpeed` | 十进制 string | 当前下载速率，单位 byte/second |

服务端沿用按任务节流，WebSocket 与 SSE 使用同一信封和参数结构。客户端同时保留 `(method, params)` 通用通知回调，并为 `falcon.onProgress` 提供可选值对象回调；解码器也接受无符号 JSON 整数计数以兼容旧发送端，忽略未知字段以允许扩展。未知通知继续交给通用回调，不参与带 `id` 的响应匹配；格式错误的进度通知仅跳过类型化回调，不影响连接和其他 RPC 响应。UI 更新切回 Qt 线程。

## 迁移与验收

1. RPC-TYPE-001 建立标识符、方法声明和结果类型，按支持的 Falcon RPC 契约编写请求与响应样例。内部接口直接更新。
2. RPC-TYPE-002 和 003 分别迁移添加与查询。HTTP 和 WebSocket 使用同组样例，比较方法名、参数位置、字段类型与返回值，覆盖启用和关闭鉴权两种配置。
3. RPC-TYPE-004 已迁移服务端成功与失败分支及 MCP 聚合查询；回归覆盖成功对象含 `error`、显式业务失败、无效参数、pairExchange 终态失败、multicall 与远程帧泵。
4. RPC-TYPE-005 迁移通知及其他方法。每个方法登记请求、结果、错误、可选字段、单位和兼容行为。复用编解码规则，分别定义 daemon、swarmd 和设备交互的业务类型。
