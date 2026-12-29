# SDK 构建组合基准（SDK-023）

**2026-12-29 · 数据归档：[sdk-build-benchmarks.json](../performance/sdk-build-benchmarks.json) · 衔接 [MOB-010 移动端协议配置](sdk-mobile-protocol-configs.zh.md)**

本页记录各构建组合的包体积、冷启动、峰值内存和传输吞吐的实测数据与口径。测量以宿主 Windows x86_64 / MSVC 19.51 / Ninja Release 作为代理，不代表移动设备真机或交叉编译产物，也不作为性能承诺或回归阈值（基线尚未在多机/多日重复采样）。

## 1. 测量口径

`scripts/benchmark_sdk_builds.py` 对每组配置完成 SDK 构建与安装后，用两个只链接 `Falcon::download` 的独立公共头消费工程测量：

- **包体积**：安装前缀中 `falcon_download.lib`、`falcon_protocols.lib`、`falcon_core.lib`、`falcon_scheduler.lib`（扩展组合另含 `falcon_plugin_ftp.lib`、`falcon_plugin_webdav.lib`、`libmetalink.lib`）、安装目录 `include/falcon/*.hpp` 总字节数与文件数（52 个，包含全部安装公共头而非 SDK-001 的 14 项白名单）、以及两个消费程序字节数。
- **冷启动**：`examples/sdk_mobile_capabilities` 连续运行 7 次，统计进程墙钟时间中位数 / p95 与峰值工作集（Windows `GetProcessMemoryInfo().PeakWorkingSetSize`）。
- **传输**：本机回环 HTTP 固定 8 MiB 负载，`examples/sdk_transfer_bench` 单连接下载并校验 SHA-256，3 次有效传输取耗时与吞吐中位数；峰值工作集另取 3 次独立测量中位数以避免计时开销干扰。

## 2. 实测结果

| 指标 | `mob-lite`（`http`） | `mob-extended`（`ftp,http,metalink,webdav`） |
|---|---|---|
| `falcon_download.lib` | 87,548 B | 87,552 B |
| `falcon_protocols.lib` | 10,763,070 B | 12,425,374 B |
| `falcon_core.lib` | 15,146,900 B | 15,147,000 B |
| `falcon_scheduler.lib` | 426,124 B | 426,128 B |
| 扩展插件库 | — | FTP 1,099,772 B + WebDAV 1,227,324 B + Metalink 219,892 B |
| 安装公共头 | 52 个 / 140,014 B | 52 个 / 140,014 B |
| 能力探针 / 传输基准程序 | 643,584 B / 643,072 B | 796,672 B / 796,672 B |
| 冷启动中位数 / p95 | 52.581 ms / 57.811 ms | 52.100 ms / 59.384 ms |
| 冷启动峰值工作集中位数 | 9,736 KiB | 9,904 KiB |
| 8 MiB 回环传输中位数 | 93.659 ms / 85.416 MB/s | 103.273 ms / 77.464 MB/s |
| 传输峰值工作集中位数 | 11,632 KiB | 11,804 KiB |

传输两次 SHA-256 均为 `277c17f6...c743c1173`，与固定负载一致。扩展组合相对最小组合多 3 个协议插件与 `expat::expat`，安装协议静态库增加约 1.66 MB、消费程序增加约 153 KB，回环单连接吞吐差异落在同机抖动范围内。

## 3. 自动化守卫

- `SDK-023.BenchmarkSelfTest`：脚本自测 allow 2/2、forbid 2/2，并校验峰值工作集读取接口；
- `SDK-023.BenchmarkReportClean`：校验归档报告 schema、两组配置完整性与 MOB-010 链接/能力/裁剪不变量。

复现实测命令（Windows/MSVC 需先进入 VS 开发环境，并指定 vcpkg 安装前缀）：

```bash
python3 scripts/benchmark_sdk_builds.py --repo <root> --prefix <vcpkg-installed-x64-windows> \
    --work-dir <temp-work-dir> --output docs/performance/sdk-build-benchmarks.json
python3 scripts/benchmark_sdk_builds.py --check-report docs/performance/sdk-build-benchmarks.json
```
