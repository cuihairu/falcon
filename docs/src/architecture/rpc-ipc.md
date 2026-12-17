# RPC 与 IPC

Falcon 有两类外部控制入口：daemon 的 Falcon RPC，以及桌面端给浏览器扩展使用的本地 HTTP IPC。二者都只负责接收请求和转换参数，最终下载仍交给 `DownloadEngine`。

## Daemon JSON-RPC

`JsonRpcServer` 默认监听 `127.0.0.1:6800`，配置项包括：

| 字段 | 默认值 | 说明 |
|------|--------|------|
| `listen_port` | `6800` | 监听端口 |
| `bind_address` | `127.0.0.1` | 绑定地址 |
| `secret` | 空 | RPC 访问令牌 |
| `allow_origin_all` | `false` | 是否允许跨源 |

如果配置了 `secret`，第一个参数必须是 `token:<secret>`。认证失败时返回 JSON-RPC error `-32001`。

## JSON-RPC 方法

常用方法如下，完整列表可调用 system.listMethods。

| 方法 | 说明 |
|------|------|
| `falcon.task.create` | 添加 URL 并立即启动任务 |
| `falcon.task.pause` | 暂停任务 |
| `falcon.task.resume` | 恢复任务 |
| `falcon.task.cancel` | 取消任务 |
| `falcon.task.get` | 查询单个任务 |
| `falcon.task.active` | 查询活跃任务 |
| `falcon.task.waiting` | 查询等待或暂停任务 |
| `falcon.task.stopped` | 查询完成、失败或取消任务 |
| `falcon.daemon.stats` | 查询全局统计 |
| `falcon.daemon.version` | 查询版本和启用特性 |
| `system.listMethods` | 列出方法 |
| `system.multicall` | 批量调用 |

`falcon.task.create` 会把 任务选项 映射到 `DownloadOptions`，例如 `dir`、`out`、`user-agent`、`referer`、`load-cookies`、`all-proxy`、`max-tries`、`retry-wait`、`max-connection-per-server`、`max-download-limit` 和 `header`。

## JSON-RPC 响应模型

任务 ID 在 RPC 中以 GID 表示：

```text
TaskId 1 -> "0000000000000001"
```

任务状态映射：

| Falcon 状态 | RPC 状态 |
|-------------|------------|
| `Preparing` / `Downloading` | `active` |
| `Pending` | `waiting` |
| `Paused` | `paused` |
| `Completed` | `complete` |
| `Failed` | `error` |
| `Cancelled` | `removed` |

`tellStatus` 返回的核心字段包括 `gid`、`status`、`totalLength`、`completedLength`、`downloadSpeed`、`errorMessage` 和 `files`。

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
