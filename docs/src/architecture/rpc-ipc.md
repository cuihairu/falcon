# RPC 与 IPC

Falcon 有两类外部控制入口：daemon 的 aria2 兼容 RPC，以及桌面端给浏览器扩展使用的本地 HTTP IPC。二者都只负责接收请求和转换参数，最终下载仍交给 `DownloadEngine`。

## Daemon JSON-RPC

`JsonRpcServer` 默认监听 `127.0.0.1:6800`，配置项包括：

| 字段 | 默认值 | 说明 |
|------|--------|------|
| `listen_port` | `6800` | 监听端口 |
| `bind_address` | `127.0.0.1` | 绑定地址 |
| `secret` | 空 | aria2 风格 token |
| `allow_origin_all` | `false` | 是否允许跨源 |

认证方式兼容 aria2：如果配置了 `secret`，第一个参数必须是 `token:<secret>`。认证失败时返回 JSON-RPC error `-32001`。

## JSON-RPC 方法

当前 JSON-RPC 支持的方法：

| 方法 | 说明 |
|------|------|
| `aria2.addUri` | 添加 URL 并立即启动任务 |
| `aria2.pause` | 暂停任务 |
| `aria2.unpause` | 恢复任务 |
| `aria2.remove` | 取消任务 |
| `aria2.tellStatus` | 查询单个任务 |
| `aria2.tellActive` | 查询活跃任务 |
| `aria2.tellWaiting` | 查询等待或暂停任务 |
| `aria2.tellStopped` | 查询完成、失败或取消任务 |
| `aria2.getGlobalStat` | 查询全局统计 |
| `aria2.getVersion` | 查询版本和启用特性 |
| `system.listMethods` | 列出方法 |
| `system.multicall` | 批量调用 |

`aria2.addUri` 会把 aria2 风格 option 映射到 `DownloadOptions`，例如 `dir`、`out`、`user-agent`、`referer`、`load-cookies`、`all-proxy`、`max-tries`、`retry-wait`、`max-connection-per-server`、`max-download-limit` 和 `header`。

## JSON-RPC 响应模型

任务 ID 在 RPC 中以 GID 表示：

```text
TaskId 1 -> "0000000000000001"
```

任务状态映射：

| Falcon 状态 | aria2 状态 |
|-------------|------------|
| `Preparing` / `Downloading` | `active` |
| `Pending` | `waiting` |
| `Paused` | `paused` |
| `Completed` | `complete` |
| `Failed` | `error` |
| `Cancelled` | `removed` |

`tellStatus` 返回的核心字段包括 `gid`、`status`、`totalLength`、`completedLength`、`downloadSpeed`、`errorMessage` 和 `files`。

## XML-RPC

仓库中保留 `XMLRPCServer`，同样面向 aria2 兼容接口。当前内置方法包括：

- `aria2.addUri`
- `aria2.remove`
- `aria2.pause`
- `aria2.unpause`
- `aria2.tellStatus`
- `aria2.getGlobalStat`
- `aria2.getVersion`
- `system.listMethods`

JSON-RPC 是当前 daemon CMake target 中直接编译的主要 RPC 实现。XML-RPC 文档应按兼容层看待，避免假设它与 JSON-RPC 的参数覆盖范围完全一致。

## WebSocket

`WebSocketServer` 定义了实时事件推送能力，事件类型包括下载开始、暂停、完成、错误、进度、任务添加/移除和 BT 元数据完成。

当前它更像 daemon RPC 的补充通道，适合做实时 UI 或远程控制面板。业务命令仍应优先通过明确的 RPC 方法建模。

## 桌面端本地 IPC

桌面应用内置 `HttpIpcServer`，用于接收浏览器扩展发送的下载请求。它监听本机地址，当前接口为：

```http
POST /v1/add
Content-Type: application/json

{
  "url": "https://example.com/file.zip",
  "filename": "file.zip",
  "referrer": "https://example.com/",
  "user_agent": "Mozilla/5.0 ...",
  "cookies": "a=b; c=d"
}
```

成功时返回：

```json
{"ok": true}
```

HTTP 状态码为 `202 Accepted`。缺少 URL、JSON 非法、路径错误、方法错误或请求体过大时分别返回 400、404、405 或 413。

## 浏览器扩展链路

浏览器扩展默认配置：

| 配置 | 默认值 |
|------|--------|
| `enabled` | `true` |
| `apiBaseUrl` | `http://127.0.0.1:51337` |
| `launchFalconIfUnavailable` | `true` |
| `sniffMedia` | `true` |
| `includeCookiesOnSend` | `false` |

典型链路：

```text
Chrome downloads/webRequest
  |
  v
service_worker.js
  |
  | POST /v1/add
  v
Desktop HttpIpcServer
  |
  v
MainWindow::on_download_requested()
  |
  v
DownloadEngine::add_task() + start_task()
```

扩展发送成功后会取消并擦除浏览器自身下载记录，让 Falcon 接管下载。

## 安全边界

- Daemon RPC 如需暴露到非本机地址，必须配置 token，并明确跨源策略。
- Desktop IPC 当前以本机使用为目标，浏览器扩展 host permission 包含 `127.0.0.1` 和 `localhost`。
- IPC 请求可以携带 cookie，但扩展默认不发送 cookie，避免无意泄露凭据。
- RPC/IPC 层不应直接访问协议实现细节，只能通过 `DownloadEngine` 或稳定服务接口控制任务。
