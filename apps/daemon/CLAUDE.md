[根目录](../../CLAUDE.md) > apps > **falcon-daemon**

---

# falcon-daemon - 后台守护进程

## 变更记录 (Changelog)

> **变更条目不再写在本文件里。** CLAUDE.md 每个会话全文常驻上下文，Claude Code 的单文件警戒线是 40,000 字符：根目录文件超限 = 每个会话白耗上下文，子目录文件超限 = 只加载前 40k、排在变更记录后面的正文被截掉。本段只留指针。
>
> - **历史条目**（2025-12 ～ 2026-10，共 25 条）已整体迁至 `changelog/apps/daemon/`，按月分文件：`changelog/apps/daemon/<YYYY-MM>.md`；索引与约定见 `changelog/README.md`。
> - **新条目**写在当月归档文件**顶部**：`changelog/apps/daemon/<YYYY-MM>.md`（当月文件不存在则新建，文件头两行照抄既有月文件）。格式不变：`### YYYY-MM-DD - 标题` + 要点 bullet。
> - **查历史**：`grep -rn "<关键词>" changelog/`，或按大致日期直接读对应月份文件。

---

## 模块职责

`falcon-daemon` 是 Falcon 下载器的后台守护进程，提供以下能力：

1. **常驻后台**：作为系统服务持续运行（`--daemon` 模式、PID 文件、信号处理）
2. **Falcon RPC**：HTTP + JSON-RPC 2.0，`token:<secret>` 认证，
   使用 Falcon 的原生 RPC 方法
3. **事件流订阅**：同端口 WebSocket 升级，推送 RPC 状态通知与
   Falcon 扩展进度通知
4. **任务持久化**：SQLite 状态/进度实时落库，停机保存、重启恢复
5. **多客户端支持**：无状态 HTTP 请求，天然支持多客户端并发
6. **MCP 工具面**：同端口 `/mcp` 端点（Model Context Protocol，Streamable
   HTTP，默认关），22 个下载/设备/搜索工具暴露给 AI host（Claude Desktop/Code、Cursor
   等），Bearer 鉴权 + 会话管理，`tools/call` 翻译到既有 Falcon RPC；
   另附 stdio 薄壳 `falcon-mcp`（stdin/stdout 行协议转发 `/mcp`，供假设
   stdio 传输的 AI 编码工具接入）；`GET /mcp` SSE 通知流推送任务状态/进度
   （阶段 2 增量 3，见「对外接口」小节）

### 包内静态库（2026-09-25 拆库，源零改动）

| Target | 内容 | 消费方 |
|---|---|---|
| `falcon_ws_protocol` | RFC 6455 帧编解码（websocket_frame，零外部依赖） | daemon rpc 两库 + `falcon-swarmd` 包 |
| `falcon_daemon_core` | DaemonManager 生命周期/信号/停机排水（daemon.cpp） | main.cpp + swarmd main 形态参照 |
| `falcon_daemon_mcp_stdio` | MCP stdio 桥层（mcp_stdio 行协议 + mcp_curl_post 传输；仅 nlohmann_json + CURL，不链 core） | `falcon-mcp` 可执行 + rpc_tests |

## 源码结构

```
apps/daemon/src/
├── main.cpp                  # 入口：参数解析 → DaemonManager 组装与接线
├── daemon/
│   ├── daemon.hpp/.cpp       # DaemonManager：生命周期、信号、pid 文件、停机排水
│   ├── config.hpp/.cpp       # daemon.json 配置文件加载（JSON → 配置结构，
│   │                         #   优先级 CLI > 文件 > 默认值；~ 路径展开）
│   └── (daemonize POSIX 细节)
├── rpc/
│   ├── json_rpc_server.hpp/.cpp  # Falcon JSON-RPC 2.0 服务器（30 个方法）
│   │                             #   + WebSocket 升级与通知广播（RpcEventBridge）
│   │                             #   + /mcp 路由（McpServer 委托 + 异常边界）
│   ├── mcp_server.hpp/.cpp       # MCP Streamable HTTP 端点（initialize 握手/
│   │                             #   会话表/tools/list 静态 schema/tools/call
│   │                             #   翻译层；与 /jsonrpc 同端口同鉴权事实源）
│   ├── websocket_frame.hpp/.cpp  # RFC 6455 帧编解码（握手应答/掩码/分片，
│   │                             #   自实现 SHA1+base64，无 OpenSSL 依赖）
│   ├── websocket_rpc_client.hpp/.cpp # WebSocket JSON-RPC 客户端（单连接
│   │                             #   承载请求/响应与通知；随
│   │                             #   falcon_daemon_rpc_client 库供桌面链接）
│   ├── json_rpc_client.hpp/.cpp  # JSON-RPC 2.0 客户端（libcurl；随
│   │                             #   falcon_daemon_rpc_client 库供桌面链接）
│   └── rpc_snapshots.hpp/.cpp  # Falcon JSON → TaskSnapshot/GlobalStats 转换
└── storage/
    ├── task_storage.hpp/.cpp         # SQLite 持久化（TaskRecord CRUD）
    └── task_storage_listener.hpp/.cpp # IEventListener → 实时落库

apps/daemon/tools/          # MCP stdio 薄壳（falcon-mcp）
├── mcp_stdio.hpp/.cpp                 # McpStdioBridge：stdin 行 → POST /mcp
│                                      #   → stdout 行；会话捕获/附带/404 清除/
│                                      #   EOF DELETE 拆除；传输失败信封
├── mcp_curl_post.hpp/.cpp             # HttpPostFn 的 curl 实现（逐请求句柄）
└── falcon-mcp.cpp                     # 主程序（--rpc-url/--secret/--version）
```

---

## 入口与启动

### 编译与运行

```bash
# 编译
cmake -B build -DFALCON_BUILD_DAEMON=ON
cmake --build build --target falcon-daemon

# 前台运行（调试用）
./build/bin/falcon-daemon --enable-rpc --rpc-listen-port 6800

# 经配置文件运行
./build/bin/falcon-daemon --conf-path /etc/falcon/daemon.json

# 后台运行（守护进程模式）
./build/bin/falcon-daemon --daemon --enable-rpc --pid-file /var/run/falcon-daemon.pid
```

### 命令行参数

```bash
falcon-daemon [OPTIONS]

Global Options:
  -h, --help                  显示帮助
  --conf-path <file>          配置文件（JSON）；默认尝试
                              ~/.config/falcon/daemon.json（存在才加载）
  --no-conf                   不加载任何配置文件（显式 --conf-path 也忽略）

RPC Options:
  --enable-rpc[=true|false]   启用 JSON-RPC 服务器（默认 false）
  --rpc-listen-port <port>    监听端口（默认 6800）
  --rpc-secret <token>        要求 params 首位为 token:<token>（缺省不鉴权）
  --rpc-allow-origin-all      附加 CORS 头（Access-Control-Allow-Origin: *）
  --rpc-listen-host <ip>      绑定地址（默认 127.0.0.1）

MCP Options:
  --enable-mcp[=true|false]   启用 MCP 端点 /mcp（默认 false；启用时隐含启用 RPC；
                              未配 rpc.secret 时端点整体 403 拒绝）

Daemon Options:
  -d, --daemon                后台守护进程模式（POSIX）
  --pid-file <path>           PID 文件路径
  --working-dir <dir>         工作目录
  --log-file <path>           日志文件（重定向 stdout/stderr）
  --task-db <path>            任务数据库路径（默认 ~/.config/falcon/tasks.db）

Windows Service Options（仅 Windows）:
  --install-service           安装为 Windows 服务
  --uninstall-service         卸载 Windows 服务
  --service-name <name>       服务名（默认 falcon-daemon）
```

### MCP stdio 薄壳（falcon-mcp，独立二进制）

```bash
falcon-mcp [OPTIONS]

  --rpc-url URL   daemon 基址（默认 http://127.0.0.1:6800）
  --secret TOKEN  Bearer 凭据（daemon rpc.secret；未配则不发 Authorization）
  -h, --help      显示帮助
  --version       显示版本（取本包 project VERSION）

# MCP host（如 Claude Code）的 mcpServers 配置示例：
#   {"command": "/usr/local/bin/falcon-mcp",
#    "args": ["--rpc-url", "http://127.0.0.1:6800", "--secret", "YOUR_TOKEN"]}
```

### 配置文件（daemon.json）

加载时机与优先级：**命令行显式参数 > 配置文件 > 内置默认值**。
配置文件在 daemonize 之前加载（pid_file/working_dir/log_file 影响守护化
行为）；显式 `--conf-path` 指定的文件必须存在且合法，否则进程报错退出；
默认路径存在才加载、不存在静默跳过。

```json
{
  "rpc": {
    "enabled": true,
    "host": "127.0.0.1",
    "port": 6800,
    "secret": "YOUR_TOKEN",
    "allow_origin_all": false
  },
  "mcp": {
    "enabled": true
  },
  "daemon": {
    "run_as_daemon": false,
    "pid_file": "/var/run/falcon-daemon.pid",
    "working_dir": "/var/lib/falcon",
    "log_file": "/var/log/falcon/daemon.log"
  },
  "storage": {
    "task_db_path": "~/.config/falcon/tasks.db"
  },
  "download": {
    "max_concurrent_tasks": 5,
    "max_overall_speed_limit": 0
  },
  "p2sp": {
    "share": {
      "enabled": false,
      "mode": "standard",
      "one_way": false,
      "ttl_s": 86400,
      "hash_delay_s": 0,
      "announce_mirrors": true
    },
    "rendezvous": {
      "host": "127.0.0.1",
      "port": 7800,
      "server_token": "",
      "group_token": "",
      "advertise_addr": "",
      "advertise_direct": true
    }
  }
}
```

- `p2sp.share.enabled` 开启后，下载完成的任务经 SwarmAnnouncer 向
  Rendezvous Service 公告（R1 文件哈希 + R2 镜像 URL），并做 TTL 续租/
  文件消失撤下/内容变化重公告；`mode=standard` 上送 name/size，
  `hash_only` 仅哈希；`one_way` = 只下载不共享（等同 enabled=false）；
  `announce_mirrors=false` 仅公告文件不公告镜像 URL
- `p2sp.rendezvous` 为 SwarmClient 接入参数，**改动需重启**（SIGHUP 仅
  告警 "restart required"）；`p2sp.share.*` 全部热更（SIGHUP 立即生效）
- 阶段 2 起，查询面（metalink 镜像池补源）**独立于 `share.enabled`**：
  做种关闭仍会按需向 rendezvous 查询 swarm 源；数据服务（他人拉取）
  才随 `share.enabled` 启停

- 只覆盖文件中出现的键，未出现的键保持下层值
- 路径值支持 `~/` 前缀展开（HOME / USERPROFILE）
- 配置文件给出 `pid_file` 时与 `--pid-file` 行为一致（隐含创建 PID 文件）
- 未知节/未知键打印告警到 stderr 但不失败；类型错误报错退出

**SIGHUP 热重载**：向运行中的 daemon 发送 SIGHUP（或 systemd
`ExecReload=/bin/kill -HUP $MAINPID`）会重读启动时实际生效的配置
文件。可热更项立即生效：`rpc.secret`/`rpc.allow_origin_all`（已建立
的连接不受影响）与 `download` 节（引擎 setter 运行时可调）；监听
地址/端口、`mcp.enabled`、`storage.task_db_path`、`daemon` 节各项
变化仅告警"restart required"。重载失败（文件缺失/JSON 非法）保持
现有配置继续运行。`--no-conf` 启动时无文件可重载，SIGHUP 记日志
跳过。

---

## 对外接口

### Falcon JSON-RPC

- 端点：`http://<host>:<port>/jsonrpc`（`/` 同义），仅 POST
- 认证：params 首位 `token:<secret>`；未配置 secret 时跳过校验
- CORS：`--rpc-allow-origin-all` 时回显 `Access-Control-Allow-*`
- 批量调用：`system.multicall`（结果包装为 `[result]`）

方法清单（30 个，`system.listMethods` 列出 29 个，`shutdown` 为别名）：

| 分组 | 方法 |
|------|------|
| 任务操作 | falcon.task.create / pause / resume / pauseAll / resumeAll / cancel / setPriority |
| 查询 | `tellStatus`（含 Falcon 扩展字段 `priority`） `tellActive` `tellWaiting` `tellStopped` `getFiles` `getUris` `getOption` `getGlobalStat` |
| 选项 | `getGlobalOption` `changeGlobalOption`（支持 `max-overall-download-limit`、`max-concurrent-downloads`；`"none"`/`"0"` 取消限制） |
| 会话与清理 | falcon.daemon.session / falcon.daemon.shutdown / falcon.history.clear / falcon.history.remove |
| P2SP | `falcon.swarm.status`（announcer 快照） `falcon.swarm.setShare`（运行时共享开关，语义同 SIGHUP 热更） |
| 系统 | `system.listMethods` `system.multicall` |

错误码约定：

| 码 | 含义 |
|----|------|
| -32700 | 请求体不是合法 JSON |
| -32600 | 无效请求（缺 method/params 形状错误） |
| -32601 | 方法不存在 |
| -32602 | 参数错误 |
| -32603 | 服务端内部错误（dispatch 抛异常） |
| -32001 | 认证失败 |
| 1 | 任务忙/操作失败（如移除活动任务） |
| 2 | gid 不存在 |

### P2SP 数据服务与查询源（阶段 2，设计文档 `docs/developer/p2sp-network.md` §10/§11）

- **入站只读数据服务**（`p2sp.share.enabled=true` 时随公告链启动）：`GET|HEAD /by-sha256/<64hex>`——公告完成 → SHA256 → 公告同一时点把文件注册进 `ISwarmDataRegistry`；支持 `Range: bytes=a-b`（断点续传/分段消费），不可解析 416；未知哈希 404、非 hex 400、错路径 404、非 GET/HEAD 405；`Connection: close`（一连接一请求）；bind 地址从 `p2sp.advertise_addr` 派生（未配置则 0.0.0.0 随机端口），绑定失败仅告警不阻断 daemon；删除/关闭/换内容自动撤注册
- **查询源接缝**（`falcon/protocols/mirror_source.hpp`，daemon 侧 `swarm_source_provider`）：metalink 多源桥接在文档镜像池不足（<2）时经接缝查询 swarm（`falcon.swarm.query`），node 源转 `http://<addr>/by-sha256/<sha>`、url 源仅 http/https 透传、NAT 标记 `direct:false` 被过滤、去重并排除自身；失败退避 30s×2^n（cap 300s）。查询面独立于 share.enabled——做种关闭时仍可查询消费（惰性共享 SwarmClient）；坏源数据由整文件哈希校验拦截（桥接回落串行）
- **停机纪律**：`set_swarm_mirror_source_provider(nullptr)` 先于引擎排水（在途查询持 shared_ptr 拷贝，无悬垂），随后数据服务 stop

### WebSocket 事件流订阅

- 端点：`ws://<host>:<port>/jsonrpc`（`/` 同义）——与 HTTP JSON-RPC 同端口，
  GET + `Upgrade: websocket` + `Sec-WebSocket-Key` 完成升级
- 会话内双向 JSON-RPC：text 帧即请求，与 HTTP 走同一分发（token 认证、
  全部 30 个方法可用）；ping/pong、close 按 RFC 6455 处理
- 通知推送（服务端 → 客户端，JSON-RPC 通知格式，无 id）：

| 通知 | 触发 |
|------|------|
| `falcon.task.started` | 任务进入 Downloading（含 Paused 恢复） |
| `falcon.task.paused` | 任务暂停 |
| `falcon.task.completed` | 下载成功 |
| `falcon.task.failed` | 下载失败 |
| `falcon.task.cancelled` | 任务取消 |
| `falcon.onProgress` | 下载中进度更新（Falcon 扩展，每任务默认 1 秒节流） |

- params[0] 均为 `gid` + Falcon 扩展快照（`status`/`totalLength`/
  `completedLength`/`downloadSpeed`；`falcon.onProgress` 另含数值型
  `progress` 0~1）
- 认证：握手不鉴权，会话内每条请求需 `token:<secret>`；
  通知广播不受 secret 限制
  停机时服务器主动关闭全部订阅连接

### MCP 工具端点（AI host 接入，设计文档 `docs/developer/mcp-server.md`）

- 端点：`http://<host>:<port>/mcp`（与 RPC 同端口），Streamable HTTP，
  仅 POST/DELETE；`mcp.enabled`（默认 **false**）或 `--enable-mcp` 开启
  （开启时隐含启用 RPC）
- 鉴权：`Authorization: Bearer <rpc.secret>`；**未配置 secret 时端点整体
  403**（与 `/jsonrpc` 未配 secret 跳过校验的语义不同——MCP 面向 AI host，
  无凭据不放行）；凭据错误 401 + `WWW-Authenticate: Bearer`；鉴权先于
  方法路由（无凭据 GET 得 401 而非 405）
- 会话：`initialize` 忽略客户端会话头，恒新建 32-hex 会话经
  `Mcp-Session-Id` 响应头返回；后续请求校验，无效/过期会话 404；内存表
  上限 64（满逐最旧）；`DELETE /mcp` 释放会话回 204
- 版本协商：支持 `2025-06-18`（默认）与 `2025-03-26`；客户端声明的更高
  版本回退默认
- 帧语义：通知（id null）回 202；`GET /mcp` 为 SSE 通知流（见下小节）；
  PUT 等未知方法 405 + `Allow: POST, DELETE`；解析失败 400 + -32700；数组
  batch 400 + -32600（2025-06-18 已移除 batch）；非 object 标量 body
  200 + -32600 信封；未知方法 -32601；`ping` → `{}`
- 错误三层：协议层参数形状 → JSON-RPC error（-32602）；业务错误（gid
  不存在等）→ `isError: true` + `content[0].text = "Error(<code>):
  <message>"`；翻译层/分发抛异常 → -32603（异常边界防 terminate）
- 工具清单（`tools/list` 静态 schema，全部 `additionalProperties:false` +
  `title` + annotations；`tools/call` 翻译到既有 Falcon RPC，零新增业务
  逻辑；成功结果 `structuredContent` 携带与 text 一致的结构体）：

| 工具 | 映射 | annotations 要点 |
|------|------|------------------|
| `falcon_add_download` | `falcon.task.create`（`output_dir`/`filename`→`dir`/`out`；`options` 白名单外键报 Unsupported option；同名键冲突报 Conflicting arguments） | `readOnlyHint:false` |
| `falcon_list_tasks` | `tellActive`+`tellWaiting`+`tellStopped` 聚合（`status` 默认 all：三队列合并后按 offset/limit 切片） | `readOnlyHint:true` |
| `falcon_get_task` | `falcon.task.get`（含 BT 做种扩展字段） | `readOnlyHint:true` |
| `falcon_pause_task` / `falcon_resume_task` | `falcon.task.pause` / `falcon.task.resume` | — |
| `falcon_remove_task` | falcon.task.cancel | destructiveHint=true |
| `falcon_pause_all` / `falcon_resume_all` | `falcon.task.pauseAll` / `unpauseAll` | `pause_all` 带 `destructiveHint:true` |
| `falcon_get_global_stats` | `falcon.daemon.stats` | `readOnlyHint:true` |
| `falcon_get_task_files` | `falcon.task.files` | `readOnlyHint:true` |
| `falcon_get_global_option` | `falcon.daemon.options`（全量选项表，字符串值） | `readOnlyHint:true` |
| `falcon_set_global_option` | `falcon.daemon.configure`（`options` 对象透传；未知键/非法值由 daemon 侧业务错误 code 1 → isError） | — |
| `falcon_stop_seeding` | `falcon.stopSeeding`（code 1 非做种/code 2 不存在 → isError） | — |
| `falcon_pair_start` / `falcon_pair_status` / `falcon_pair_enter` | `falcon.pairStart` / `falcon.pairStatus` / `falcon.pairEnter`（DDC-005c：薄直通，业务错误与 JSON-RPC 同码同文案 → isError） | — |
| `falcon_connection_status` / `falcon_connection_probe` | `falcon.connectionStatus`（可选 `device_id` 过滤）/ `falcon.connectionProbe`（`host`+整数 `port` 1-65535，越界报协议 -32602） | `readOnlyHint:true` |
| `falcon_transfer_submit` / `falcon_transfer_status` / `falcon_transfer_cancel` | `falcon.transferSubmit`（`device_id`+`path`）/ `falcon.transferStatus`（可选 `transfer_id` 过滤）/ `falcon.transferCancel`（DDC-005c；未知 id/通道未绑定 → isError） | `transfer_cancel` 带 `destructiveHint:true` |
| `falcon_search` | `falcon.search`（`query` 必填 + options 白名单 `scopes/category/limit/min_seeds/page/sort_by/sort_desc`；`scopes` 选 `["network","local","cloud"]` 子集、默认 `["network"]`，结果带 `scope` 字段标明来源：network=engines.json 外网资源站、local=SQLite 任务历史、cloud=browse.storages 云盘根目录深度受限；daemon `search.enabled=false` 时 isError「Search service unavailable」，零外网请求） | `readOnlyHint:true`、`openWorldHint:true` |

- **stdio 薄壳 `falcon-mcp`**（阶段 2 增量 2，2026-10-08 落地）：独立小
  二进制，stdin 逐行 MCP JSON-RPC → POST `/mcp` → stdout 逐行响应；
  `Mcp-Session-Id` 自动捕获/附带、404 自动清除（host 重新 initialize 即
  恢复）、EOF 时 DELETE 拆除会话；Bearer 与 `--secret` 绑定；传输失败
  （daemon 不可达）对带 id 消息回 -32603 信封、通知静默。不链
  libfalcon-core——纯转发进程，零引擎形态；CURL 缺席时不构建

### MCP SSE 通知流（阶段 2 增量 3，2026-10-08 落地）

- 端点：`GET http://<host>:<port>/mcp`，头带 `Authorization: Bearer
  <rpc.secret>` + `Mcp-Session-Id`（先 initialize 取会话）；准入语义与
  POST/DELETE 一致（未配 secret 403 / 凭据失败 401 / 会话缺失或过期
  404，错误形状照常回发）
- 响应：200 `text/event-stream` + `Cache-Control: no-cache`，无
  Content-Length；初始注释行 `: falcon mcp stream` 后挂起——成功路径
  不关连接（断开感知靠客户端 recv：对端 EOF / 服务器停机 shutdown）
- 通知：与 WS 订阅同源（同一 `broadcast_notification`，引擎事件经
  RpcEventBridge），每条通知一行 `data: <JSON-RPC 通知信封>\n\n`；
  通知清单同 WS 表（`falcon.task*` 五种 + `falcon.onProgress`）
- 断开与重连：客户端断开或服务器停机时流拆除；host 侧重连 = 重新 GET
  （会话仍有效时无需重新 initialize；准入仅发生在开流时刻）
- 阶段 2 三增量全部落地（2026-10-08 收口）：全局选项与做种工具（13 工具）、
  stdio 薄壳（`falcon-mcp`）、SSE 进度订阅（本节）

### 查询的存储回落

引擎内存态优先；`gid → TaskId` 在引擎查不到时回落 TaskStorage
（重启后终态历史只在数据库里）。`tellWaiting`/`tellStopped`/
`getGlobalStat` 对引擎与 storage 的并集按 engine id 去重。

### 停机

`falcon.daemon.shutdown`/`shutdown` 调用 `set_shutdown_handler` 注册的回调
（main.cpp 接线 `DaemonManager::request_stop()`），走正常停机流程：
暂停全部任务 → 排水等待 → 状态落库（未完成任务以 Paused 入库，重启可恢复）。

---

## 关键依赖与配置

| 依赖库 | 用途 | 备注 |
|--------|------|------|
| Falcon::core / Falcon::protocols | 下载引擎与协议 | 必选 |
| nlohmann/json | JSON-RPC 编解码 | 必选 |
| SQLite3 | 任务持久化 | 可选；无 SQLite 时 daemon 可运行但不持久化 |
| libcurl | falcon-mcp stdio 薄壳转发 / json_rpc_client | 可选；CURL 缺席时 falcon-mcp 与 rpc_client 目标不构建 |

SQLite 可用时 `falcon_daemon_storage` 定义 `FALCON_HAS_SQLITE3`，
RPC 服务器的 storage 回落分支在该宏内。

---

## 数据模型

### 表：`tasks`（SQLite）

| 字段 | 类型 | 说明 |
|------|------|------|
| id | INTEGER PRIMARY KEY | 任务 ID（= 引擎 TaskId；create_task 支持显式插入） |
| url | TEXT | 下载 URL |
| output_path | TEXT | 输出路径（恢复时还原） |
| status | INTEGER | TaskStatus 枚举值 |
| progress | REAL | 进度（0.0 ~ 1.0） |
| total_bytes / downloaded_bytes / speed | INTEGER | 字节统计 |
| error_message | TEXT | 失败原因 |
| options_json | TEXT | DownloadOptions 序列化（getOption 回显数据源） |
| created_at / updated_at / completed_at | INTEGER | 毫秒时间戳 |

写入路径：`TaskStorageListener` 监听引擎事件实时落库（进度 1 秒节流）；
RPC 的 `pauseAll`/`unpauseAll`/`removeDownloadResult`/`purgeDownloadResult`
显式联动 storage。

---

## 测试与质量

| 测试目标 | 文件 | 覆盖 |
|----------|------|------|
| `falcon_daemon_rpc_tests` | `json_rpc_server_test.cpp` `websocket_test.cpp` `mcp_server_test.cpp` `mcp_stdio_test.cpp` | RPC 基础；WebSocket 帧协议/握手/通知/节流/停机；MCP 握手/会话/鉴权/版本协商/帧语义/工具翻译层；MCP stdio 薄壳桥逻辑（fake 传输 8 用例）+ 真 curl 回环 e2e；MCP SSE 通知流（准入三态/扇出/停机/断开/CORS） |
| `falcon_daemon_rpc_client_tests` | `json_rpc_client_test.cpp` `rpc_snapshots_test.cpp` `websocket_rpc_client_test.cpp` | 客户端 × 真实服务器回环 + 快照转换 + WS 客户端事件流 |
| `falcon_daemon_rpc_coverage_tests` | `json_rpc_server_coverage_test.cpp` | HTTP 层 + 全方法 |
| `falcon_daemon_rpc_storage_tests` | `json_rpc_storage_test.cpp` | RPC × storage 集成（回落/删除联动/批量落库/停机回调） |
| `falcon_daemon_storage_tests` | `task_storage_test.cpp` `task_storage_listener_test.cpp` | 持久化与监听器 |
| `falcon_daemon_lifecycle_tests` | `daemon_lifecycle_test.cpp` | 守护进程生命周期（POSIX） |
| `falcon_daemon_config_tests` | `config_test.cpp` | daemon.json 解析/优先级/容错/~ 展开；`p2sp` 节（share/rendezvous 全字段往返/非法 mode 告警/类型错误/节非 object/未知键告警） |
| `falcon_daemon_swarm_announcer_tests` | `swarm_announcer_test.cpp` | SwarmAnnouncer 状态机（FakeGateway 接缝注入）：公告内容与隐私过滤/TTL 续租/文件消失与内容变化/session 补差/失败退避/停机禁用语义/状态快照/运行时翻关/数据服务 registry 同步（成功注册先于公告、哈希失败不注册、文件消失 unregister、换内容 swap、关闭/翻关清表、stop 保留表） |
| `falcon_daemon_swarm_data_service_tests` | `swarm_data_service_test.cpp` | 入站数据服务（§10.3）：随机端口起服/Range 精确切片/HEAD 无体/未知哈希 404/非 hex 400/错路径 404/非 GET·HEAD 405/unregister·clear 撤服/注册文件缺失 404/stop 幂等/并发客户端；Windows 占位 skip（POSIX-only） |
| `falcon_daemon_swarm_source_provider_tests` | `swarm_source_provider_test.cpp` | 查询源 provider（§10.4/§10.5/§11，fake QueryFn 零触网）：node→数据 URL 构造/NAT 矩阵过滤/畸形 node 跳过/自身 node_id 排除/url 仅 http·https/未知类型容错/去重/畸形结果容错/成功解析且 sha 传参/失败退避抑制期跳过查询/缺 QueryFn 空表无状态 |
| `falcon_daemon_swarm_e2e_tests` | `swarm_daemon_e2e_test.cpp` | P2SP 真二进制 e2e（POSIX；fork+execv 起 falcon-swarmd + 两 falcon-daemon + 回环源，HOME 隔离）：§16.6 三铁律 + §17 Test D——announce→query 命中→删文件 retract 落空 / Rendezvous SIGKILL 中途下载无感且成品逐字节一致 / 默认 off 零公告 / **做种关 + doc 镜像拒 Range（416）→ 串行结构性不可胜，断言 plain GET ≥1 + Range GET ≥1 且成品逐字节一致（swarm 源真实参与分段）**；宏缺席单 skip 占位 |
| `falcon_daemon_main_tests` | `main_integration_test.cpp` | 真实二进制参数/退出码/配置文件加载（POSIX） |

```bash
ctest --test-dir build -R "JsonRpc|TaskStorage|StorageListener|DaemonLifecycle|MainIntegration"
```

---

## 常见问题 (FAQ)

### Q1：如何部署为 systemd 服务？

创建服务文件 `/etc/systemd/system/falcon-daemon.service`：

```ini
[Unit]
Description=Falcon Download Daemon
After=network.target

[Service]
ExecStart=/usr/local/bin/falcon-daemon --enable-rpc --rpc-listen-host 127.0.0.1 --rpc-listen-port 6800 --rpc-secret YOUR_TOKEN --task-db /var/lib/falcon/tasks.db
Restart=on-failure

[Install]
WantedBy=multi-user.target
```

### Q2：如何调用 Falcon RPC？

任意 Falcon JSON-RPC 客户端均可，例如 curl：

```bash
curl http://127.0.0.1:6800/jsonrpc -d '
  {"jsonrpc":"2.0","id":"1","method":"falcon.task.create",
   "params":["token:YOUR_TOKEN",["https://example.com/file.bin"]]}'
```

### Q3：如何监控 Daemon 状态？

- 通过 RPC 调用 `falcon.daemon.stats` / `falcon.task.active`
- `falcon.daemon.session` 获取本次会话 id

---

## 下一步开发计划

（当前无排期项；已完成：daemon.json 配置加载、SIGHUP 热重载、下载参数配置化）

---

**文档维护**：每次修改 RPC 接口、数据库模式、配置格式时，请更新本文档，并在 `changelog/apps/daemon/<YYYY-MM>.md` 顶部添加条目（本文件不写条目，约定见顶部「变更记录」段）。
