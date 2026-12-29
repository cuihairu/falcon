# MED-024 独立视频与音乐集成示例（直连 / 缓存 / 协作）

## 目标与边界

提供不依赖 Qt、Daemon、网络与真实媒体文件的独立 C++17 示例，用确定性合成负载对比视频与音乐两类资料的三种交付模式：直连源站、已验证分块缓存回放、以及按应用作用域隔离的 Swarm 协作与播放/下载缺块合并。示例与校验脚本共同构成可复现的集成契约；不实现真实 FFmpeg/Media3/AVFoundation 播放器，也不代表真实 CDN 性能基准。

## 示例契约

`examples/media_playback_modes/media_modes_demo.cpp`（目标 `media_modes_demo`，仅在 `FALCON_ENABLE_MEDIA=ON` 且 `FALCON_BUILD_EXAMPLES=ON` 时构建）接受 `--profile all|video|music`，输出 JSON：每个 profile 包含 `total_bytes`、`chunk_count` 与三种模式指标（`upstream_requests`、`upstream_bytes`、`cache_hit_bytes`、`swarm_bytes`、`coalesced_waiters`、`cross_app_denials`、`quota_used_bytes`）。

* `direct`：两次播放均按清单分块从 `IByteSource` 回源，回源字节为 `2 * total_bytes`，缓存命中为 0。
* `cache`：首轮用 `ChunkVerifier::submit()` 校验真实 SHA-256 后按 `MediaQuotaManager` 预留缓存，次轮全部命中缓存；回源字节为 `total_bytes`，缓存命中字节为 `total_bytes`，配额用量等于内容大小。
* `swarm`：通过 `PrivateSwarmIsolationGate` 在 `media-app` 作用域公告已验证分块，使用 `ChunkRequestCoalescer` 合并同键播放与下载需求；同时用完全相同摘要查询 `other-app` 确认跨应用被拒（`cross_app_denials >= 1`）。回源字节为 `total_bytes`，协作交付字节为 `total_bytes`，合并数目等于分块数。

`scripts/verify_media_modes.py` 提供 `self-test`（allow 1/1、forbid 6/6，覆盖直连命中、缓存重放回源、协作无合并、跨应用泄露、缺失 profile/模式）、`run-demo`（执行示例并校验输出后写报告）与 `check-report`。实测 Windows MSVC Ninja Release 报告归档于 `docs/performance/media-mode-comparison.json`。

## 验证

媒体开启并启用示例构建：`ctest -L MED-024` 3/3（`ExampleSelfTest`、`ExampleReportClean`、`ExampleDemoRun`）；媒体核心标签联合 119/119 通过。

## 诚实边界

负载、缺块合并与授权隔离为本地确定性模拟，指标反映模式语义与调用次数，不是网络吞吐或真实播放器延迟基准；真实设备与平台播放器适配属于 MED-016～MED-019。
