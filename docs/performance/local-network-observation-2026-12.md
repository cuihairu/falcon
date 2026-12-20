# SNIFF-009 本机网络观察验证（2026-12-20）

- 结论：默认关闭；显式开启后只读取本机 TCP 连接表，按应用 PID 与允许主机/端口范围收口。
- 明文 HTTP 只记录端口 80 的连接线索，不从端点虚构 URL、文件名或下载地址；TLS 连接只显示通用连接。
- 自动检查：12/12 通过。
- 失败项：无。

| 场景 | 结果 | 证据 |
|---|---|---|
| default-off | pass | real sampling requires --enable; no connection table is read by default |
| parse-netstat | pass | netstat TCP rows parse into endpoint, state and owning PID |
| process-attribution | pass | tasklist CSV resolves the owning process name |
| permission-failure | pass | protected or inaccessible process is reported unknown, never guessed |
| scope-pid | pass | allowed PID filter excludes other applications |
| scope-host | pass | allowed host filter excludes unlisted endpoints |
| loopback-excluded | pass | loopback connections are excluded unless explicitly enabled |
| cleartext-http-only | pass | only remote port 80 becomes a cleartext HTTP clue; TLS port 443 stays generic |
| no-url-fabrication | pass | an endpoint never becomes a URL, file name, or download candidate |
| deadline-stop | pass | session stops at the configured deadline |
| cancel-stop | pass | explicit stop returns before reading the connection table |
| report-privacy | pass | candidate records contain no credentials or request headers |

## 本机采样摘要

- 本次采样：deadline。
- 观察时长：2 秒。
- 连接表行数：288；范围内行数：110。
- 去重候选：60；明文 HTTP 连接线索：4。
- 报告默认不输出端点、进程名或原始行；这些字段只存在于进程内候选，未写入证据文件。

## 边界

1. 进程归属依赖系统接口；受保护进程解析失败时显示 unknown，不猜测应用。
2. 范围隔离由允许 PID 与允许主机共同决定，loopback 默认排除。
3. 手动停止、超时与权限失败都收口到同一停止路径，不持续读取连接表。
4. 本验证不抓包、不解密 TLS、不安装驱动，也不生成下载任务。
