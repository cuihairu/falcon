# 统一下载契约与三入口同用例验收（SDK-002 / DLC-082）

**2026-12-29 · 衔接 [公共 SDK 设计](sdk-platform.zh.md) 与 [DLC-106h 三入口一致性](../../scripts/verify_app_switch.py)**

自有产品（CLI、daemon JSON-RPC、桌面进程内后端）共用同一套 `Falcon::download` 引擎语义，不各自实现下载状态机。本页记录可复现的验证口径，防止“同一入口能跑通”被误写成“三入口行为一致”。

## 1. 统一用例

`scripts/verify_app_switch.py` 在本机回环 HTTP 源上固定同一份 1 MiB + 137 字节负载（`ETag: "fixture-etag"`、`Accept-Ranges: bytes`、支持 206 Range），每个入口按相同顺序执行两组用例：

| 用例 | 预置状态 | 下载选项 | 必须观测 |
|---|---|---|---|
| `fresh` | 输出目录为空 | `resume_enabled=false`、单连接、关闭多源发现 | 完整下载，SHA-256 与源一致 |
| `resume` | 预置 `fixture.bin.falcon.tmp`（前 64 KiB）与 `.stream-checkpoint` | `resume_enabled=true`、单连接、关闭多源发现 | 至少一次 HTTP 206 Range 请求，完整下载，SHA-256 与源一致 |

三个入口的调用方式：

- **CLI**：`falcon-cli <url> -d <dir> -o fixture.bin -C <empty-config> -c 1 -q [--continue|--no-continue]`；空配置确保不依赖账号或发现服务。
- **daemon JSON-RPC**：`falcon-daemon --no-conf --enable-rpc=true`，`falcon.task.create` 传 `dir`/`out`/`continue`/`max-connection-per-server=1`/`expected-sha256`/`p2sp-share=false`，轮询 `falcon.task.get` 至 `complete`。
- **桌面进程内后端**：`falcon_desktop_app_switch_consumer <url> <dir> <sha256> [resume]`，直接构造 `DownloadEngine`，固定 `max_connections=1`、`pull_multi_source=false`、`expected_sha256`，并在 `resume` 参数下开启 `options.resume_enabled`。

每个入口成功后逐文件核验 SHA-256，并写入 `app-switch-results.csv`（6 行，全部 `matches_fixture=true`）。`resume` 每组三个入口均独立断言 HTTP `range_responses` 有增量，确保不是靠重新全量下载绕过续传。

## 2. 检查点格式契约

原生流会话的断点 sidecar 为 `<output>.falcon.tmp.stream-checkpoint`，内容格式：

```text
prefix total "<url_scope>" "<etag>"\n
```

其中 `url_scope` 是任务 URL 的 SHA-256，`etag` 必须是带引号的强 ETag；两侧字段按 C++ `std::quoted` 规则转义（值内的 `"` 与 `\` 前加 `\`）。`read_http_stream_checkpoint()` 同时校验：文件尾无多余内容、强 ETag、前缀非空且小于总长、`.falcon.tmp` 实际大小不小于 `prefix`、URL 指纹一致、以及已知 `file_info.total_size` / `file_info.etag` 不冲突。验收脚本的 `seed_partial()` 必须与 `std::quoted` 保持一致，否则读取端会拒绝检查点并退化为全量下载。

## 3. 验证记录

Windows MSVC 18 / Ninja Release，2026-12-29：

- `DLC106h.AppSwitchConsistency`：通过；`app-switch-results.csv` 六行 `fresh/{cli,daemon,desktop}` 与 `resume/{cli,daemon,desktop}` 全部与源 SHA-256 一致，三个 resume 入口均各自触发 206 Range。
- `DLC106f.DesktopInProcessSdkDownload`：通过。

诚实边界：本用例覆盖单源 HTTP 的 fresh 与断点续传；多源分片、P2SP 与鉴权代理由各自专项用例覆盖，不在此处推断。
