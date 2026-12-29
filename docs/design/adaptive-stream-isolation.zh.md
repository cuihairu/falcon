# MED-020 HLS/DASH 清单、码率与分片版本隔离

## 目标与边界

为自适应码率流提供确定性的缓存与缺块合并隔离键，确保 HLS 与 DASH、不同清单、清单版本、码率档位、分片版本和分片序号之间绝不串用缓存字节或合并上游请求，同时把读取与 Swarm 分享授权完整留给既有 MED-007 `MediaAccessRegistry`，不另开授权旁路。实现位于 `<falcon/media/adaptive_stream_catalog.hpp>` 与 `libs/media/src/adaptive_stream_catalog.cpp`。本组件负责清单注册、隔离键推导与授权闸门，不解析真实 m3u8/MPD 文本或执行分片网络下载。

## 契约

* `AdaptiveStreamFormat{Hls, Dash}`；`AdaptiveStreamManifest{format, issuer, content_id, manifest_id, manifest_version, expires_at_epoch, variants}`，`AdaptiveVariant{bitrate_bps, chunk_version, total_size, chunks, segment_uris}`。每个变体的 `chunks` 与 `segment_uris` 数量必须一致，并由 `validate_content_manifest()` 校验分块顺序、连续性、无重叠、摘要非空与总大小自洽。
* `register_manifest()` 按 `(format, content_id, manifest_id)` 要求 `manifest_version` 严格递增，拒绝 `older_or_duplicate_manifest_version`、过期 `manifest_expired`、空身份/变体 `invalid_adaptive_manifest`、非法变体 `invalid_adaptive_variant` 与重复 `(bitrate_bps, chunk_version)` `duplicate_variant`。
* `authorize_chunk(request, identity, access, now_epoch)` 顺序校验：请求字段 → `unknown_manifest` → `stale_manifest_version` → `manifest_expired` → `unknown_variant` → `chunk_out_of_range`，随后调用原授权流程 `access.check_read(identity, content_id, now_epoch)`（当 `allow_swarm_share=true` 时再调用 `access.check_share()`），将 `MediaAccessDecision` 映射为稳定 `read_*` / `share_*` 原因码。
* 通过后返回 `AdaptiveChunkDescriptor{offset, length, sha256, segment_uri, total_size}`、`cache_key` 与可直接交给 MED-013 `ChunkRequestCoalescer` 的 `ChunkKey{cache_key, manifest_version, chunk_index}`。`adaptive_variant_cache_key()` 将格式名与所有字符串字段十六进制编码、数值字段 16 位十六进制定长编码后以 `|` 拼接，含分隔符的 ID 不会互相伪装。
* 因 `cache_key` 覆盖 `(format, content_id, manifest_id, manifest_version, bitrate_bps, chunk_version, chunk_index)` 全维度，切换码率、清单版本或分片版本会得到不同的合并与缓存键；同键请求仍由 `ChunkRequestCoalescer` 合并为单次上游请求。

## 验证

`libs/media/tests/unit/adaptive_stream_catalog_test.cpp` 8 项 GTest（`MED-020` 标签，媒体开启构建）：

1. 相同内容下 HLS 与 DASH 的缓存键和合并键互不相等。
2. 码率、分片版本与分片序号各自隔离并返回对应描述符。
3. 清单版本单调递增、旧版本拒绝、新版本隔离。
4. 保留原有读取与分享授权（身份不匹配、只读、分享未授权、授权过期）。
5. 未知清单、过期清单、未知变体与越界分片拒绝。
6. 非法清单/变体注册拒绝（重复变体、URI 数量不匹配、分块越界）。
7. 含 `|` 的 ID 不别名串用。
8. 与 `ChunkRequestCoalescer` 集成：不同变体各自发起一次上游请求而不被错误合并。

实测 Windows MSVC Ninja Release（`FALCON_ENABLE_MEDIA=ON`）：`ctest -L MED-020` 8/8；媒体标签联合 103/103 通过。

## 诚实边界

不解析 HLS/DASH 播放列表语法、不计算变体切换策略、不执行真实 CDN 请求；真实播放器的码率自适应与 `MediaAccessRegistry` 宿主授权接线仍由集成层负责。
