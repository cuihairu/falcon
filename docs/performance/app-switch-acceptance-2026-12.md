# 应用端切换验收（2026-12）

原始样本见 [CSV 报告](app-switch-acceptance-2026-12.csv)。验收由 `scripts/verify_app_switch.py` 驱动，覆盖 CLI、`falcon-daemon` JSON-RPC 与桌面进程内下载后端三条路径。

## 方法

- 用固定确定性字节模式生成本机 HTTP 文件（1 MiB + 137 字节），SHA-256 为 `0918b672cc9f364d5d0f4767e29316c5eec154af73d0dbb9ab8f8e5a764ce890`。
- CLI：空配置文件 `{}`、单连接、禁用续传，直接下载到独立输出目录。
- daemon：`--no-conf` 启动 JSON-RPC，任务选项显式 `p2sp-share=false`，经 `falcon.task.create` / `falcon.task.get` 完成下载，随后关闭 daemon。
- 桌面：`falcon_desktop_app_switch_consumer` 调用真实 `make_inprocess_backend()`，关闭多源发现（`pull_multi_source=false`），下载后要求整文件校验快照为 Passed。
- 三条路径均未启动账号服务、accountd 或发现/Rendezvous 服务；输出文件由 Python 验收脚本独立计算 SHA-256，不依赖应用自报摘要。

## 结果

| 路径 | 输出 SHA-256 | 与固定文件一致 |
|---|---|---|
| CLI | `0918b672cc9f364d5d0f4767e29316c5eec154af73d0dbb9ab8f8e5a764ce890` | 是 |
| daemon JSON-RPC | `0918b672cc9f364d5d0f4767e29316c5eec154af73d0dbb9ab8f8e5a764ce890` | 是 |
| 桌面进程内后端 | `0918b672cc9f364d5d0f4767e29316c5eec154af73d0dbb9ab8f8e5a764ce890` | 是 |

三条路径摘要完全一致且等于源文件摘要，说明固定文件在 CLI、桌面与 daemon 三个应用端切换后仍落到同一个可校验成品；停止账号和发现服务不影响下载完成。

## 复现

```bash
python scripts/verify_app_switch.py \
  --cli build-msvc/bin/Debug/falcon-cli.exe \
  --daemon build-msvc/bin/Debug/falcon-daemon.exe \
  --desktop-consumer build-msvc/bin/Debug/falcon_desktop_app_switch_consumer.exe \
  --work-dir <临时目录>
```

本次环境为 Windows / VS2026 Debug，本地回环 HTTP；脚本在临时目录写出每路径输出、daemon 日志与 `app-switch-results.csv`，结束后关闭本地 HTTP 服务与 daemon 子进程。
