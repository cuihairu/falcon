# Falcon 媒体读取、缓存与授权共享

**设计草案 · 2026-12-27 · 基线 `ca0e8d74`**

目标是让视频、音乐和在线教育应用通过同一套数据源读取自有或获授权的资源。播放器负责解码、时间轴、字幕与播放控制，Falcon 负责按需读取、预取、缓存和传输。参见[公共 SDK 与私有 P2SP](sdk-platform.zh.md)、[已有分段拉取](p2sp-segmented-pull.md)。

## 当前边界

现有 [StreamReader](../../libs/protocols/include/falcon/http/stream_reader.hpp) 顺序接收 HTTP 响应，[IDownloadOutput](../../libs/core/include/falcon/download_output.hpp) 支持按偏移写入。两者没有提供播放器按偏移请求数据、等待缺块和取消读取的统一接口。[桌面设置](../../apps/desktop/src/pages/settings_page_sections.cpp#L1161) 中的缓冲阈值也尚未生效。

[SwarmSourceProvider](../../apps/daemon/src/daemon/swarm_source_provider.hpp) 通过全文件 SHA-256 查找来源，[SwarmAnnouncer](../../apps/daemon/src/daemon/swarm_announcer.cpp#L171) 从完成事件公告资源，[分片拉取器](../../libs/protocols/src/pull/segmented_puller_shards.cpp#L956) 最终校验完整文件。下载位图能记录写入进度，不能证明单块来自正确版本。媒体端要在文件完成前读取节点数据，需要可信的分块验证依据。

## 一次播放如何执行

以用户打开一段英文课程视频、随后拖动到 50 分钟为例。

1. 宿主提交已授权的来源、资源版本和访问范围，创建读取会话。播放器根据容器索引把时间位置映射到字节区间，必要时先读取文件尾部。未知长度、不能跳转的源明确报告能力限制。
2. 拟议的 `IByteSource` 暴露 `open / read_at / prefetch / cancel_pending_reads / close`。读取带截止时间和取消标识，返回字节数及状态。区分短读、暂不可用、超时、取消、真正 EOF 与源版本变更。
3. 在账号与授权域内查缓存，合并相同缺块请求。优先级依次为当前缺块、即将播放、预取、离线补全。结合缓冲余量、来源延迟和带宽预算决定何时回源，避免等待慢节点导致卡顿。
4. 跳转后增加读取代次并取消旧预取。已返回的旧请求不得交给新位置的读取者。同一分块若仍有其他读取者，保留其传输。播放中、写入中和已离线固定的块受淘汰保护。
5. 若宿主请求完整离线文件，复用同版本可用块并补齐缺口，按内容策略完成整体验证及文件发布。关闭播放会话释放读引用，不应取消其他消费者的离线下载。

## 数据可信度与分享边界

| 条件 | 读取和缓存 | 节点分享 |
|---|---|---|
| 只有获准的源站或 CDN | 可按原访问策略播放，缓存绑定来源、账号及版本 | 默认关闭 |
| 只有可信整文件摘要 | 未完成前由原授权源提供播放数据，来自节点的临时数据须等完整校验 | 完整校验且授权允许后才可公告 |
| 有可信发布者提供的版本化分块清单 | 校验分块范围、长度和摘要，成功后原子发布到对应缓存 | 仅公告已验证且获准的区间，提供端也验证读取权限 |
| 授权过期、用户关闭上传、版本变化 | 分别执行访问限制、停止上传或隔离旧缓存 | 撤回受影响公告并拒绝后续取块 |

内容清单至少包含发行方、内容 ID、版本、总长度、分块边界及摘要。每个分块由缺失进入拉取、待验、已验或失败状态。失败时丢弃异常块，受限重试或按策略回源。不得把令牌、带签名的私有 URL 或 DRM 密钥发布到节点目录。离线许可、播放许可与再分发许可分别判断。

## 接入方式与验证顺序

先用单机 HTTP 源和模拟字节数据测试随机访问，再提供仅回环地址可访问的会话代理。播放器使用短期不可猜测的资源地址，代理只读已登记资源，拒绝任意 URL 转发，关闭会话后立即失效。随后接入原生播放器数据源和远程 NAS。平台后台执行约束由宿主处理。

| 编号 | 优先级 | 交付与验收 |
|---|---|---|
| MED-001 | P0 | 分清 Stream 读取、Cache 存储、Content 清单、Media 播放策略和 Swarm 来源。关闭媒体后基础包可独立构建。**已交付（2026-12-29）**：可选 `libs/media` 五层契约库与静态边界守卫，见下文「MED-001 分层落地」。 |
| MED-002 | P0 | 随机读取接口覆盖短读、取消、超时、EOF 和并发关闭。**已交付（2026-12-29）**：`falcon/media/random_access_reader.hpp` 的 `RandomAccessReader` 与 9 项脚本化单测，见下文「MED-002 随机读取语义」。 |
| MED-003 | P0 | 版本化内容清单，拒绝范围重叠、缺口及过期版本。**已交付（2026-12-29）**：`VersionedManifestCatalog` 与 8 项单测，见下文「MED-003 版本化清单目录」。 |
| MED-004 | P0 | 校验来源与分块，错误块不能交给播放器或公告。**已交付（2026-12-29）**：`ChunkVerifier` 与 8 项单测，见下文「MED-004 分块校验闸门」。 |
| MED-005 | P0 | 内存和磁盘缓存索引，崩溃重启不暴露半写块。**已交付（2026-12-29）**：`IndexedByteCache` 与 8 项单测，见下文「MED-005 缓存索引与恢复」。 |
| MED-006 | P0 | 按播放截止时间调度，后台下载并发时测量首帧和卡顿。**已交付（2026-12-29）**：`PlaybackDeadlineScheduler` 与 7 项模拟并发压力单测，见下文「MED-006 截止时间调度与遥测」。 |
| MED-007 | P0 | 账号与应用隔离，拒绝未获授权的读取及上传。**已交付（2026-12-29）**：`MediaAccessRegistry` 与 7 项隔离单测，见下文「MED-007 账号与应用隔离」。 |
| MED-008 | P1 | 提取 Swarm 客户端，独立宿主无须嵌入 Daemon。**已交付（2026-12-30）**：独立目标 `Falcon::media_swarm_client`、注入式传输与可选 libcurl 传输、真 Ed25519 验签回环验收，见下文「MED-008 独立 Swarm 客户端」。 |
| MED-009 | P1 | 仅共享已验证且获准的部分区间，淘汰时撤回公告。**已交付（2026-12-30）**：`PartialShareManager` 与 6 项闸门/撤回单测，见下文「MED-009 部分区间共享与撤回」。 |
| MED-010 | P1 | CDN、源站及节点选择，慢节点或断线时验证回源。**已交付（2026-12-30）**：`MediaSourceArbiter` 与 9 项选择/回源单测，见下文「MED-010 源选择与回源」。 |
| MED-011 | P1 | 连续跳转及预取取消，迟到回调不能错位。**已交付（2026-12-30）**：`SeekPrefetchCoordinator` 与 8 项代次/并发迟到回调单测，见下文「MED-011 连续跳转与迟到回调」。 |
| MED-012 | P1 | 回环代理验证 HEAD、Range、206、416 及会话过期。**已交付（2026-12-30）**：`MediaHttpRangeSession` 与 3 项单测 + 独立宿主回环代理验收，见下文「MED-012 HTTP Range 会话验证」。 |
| MED-013 | P1 | 播放与下载合并相同缺块，验证只向上游请求一次。 |
| MED-014 | P1 | 配额、离线固定与淘汰，验证空间不足时的明确返回。 |
| MED-015 | P1 | 记录首帧、重缓冲、跳转耗时、回源量和缓存命中，不记录凭据。 |
| MED-016 | P2 | FFmpeg 适配，验证头尾索引和跳转。 |
| MED-017 | P2 | Android Media3 适配，真机验证读取、取消和关闭。 |
| MED-018 | P2 | iOS AVFoundation 适配，按格式记录支持范围。 |
| MED-019 | P2 | HarmonyOS 播放器适配，验证宿主生命周期。 |
| MED-020 | P2 | HLS/DASH 按清单、码率和分片版本隔离，保留原授权流程。 |
| MED-021 | P2 | 下一首预加载，切歌后释放过期读取。 |
| MED-022 | P2 | NAS 远程读取，验证断线恢复与权限收回。 |
| MED-023 | P2 | 私有 Swarm 验证多应用同摘要隔离。 |
| MED-024 | P2 | 提供独立视频与音乐集成示例，比较直连、缓存、协作三种模式。 |

## MED-001 分层落地（2026-12-29）

新增默认关闭的 `FALCON_ENABLE_MEDIA` 构建开关与可选库 `libs/media`（`Falcon::media`），把五类职责落到彼此独立的头/实现：

| 层 | 文件 | 职责与禁止依赖 |
|---|---|---|
| Stream 读取 | `falcon/media/byte_source.hpp` | `IByteSource::read_at` 按偏移/截止时间/代次读取，区分 `ShortRead`/`Unavailable`/`Timeout`/`Cancelled`/`Eof`/`VersionChanged`；不依赖其他四层 |
| Content 清单 | `falcon/media/content_manifest.hpp` | 版本化分块清单与 `validate_content_manifest`（身份、有效期、重叠、缺口、越界、重复索引、空摘要）；不依赖其他四层 |
| Cache 存储 | `falcon/media/cache_store.hpp` | `IByteCacheStore` 只接受按 `(content_id, version, chunk_index)` 键入的已验证分块与 pin/unpin；仅依赖 Content 清单类型 |
| Swarm 来源 | `falcon/media/swarm_source.hpp` | `ISwarmChunkSource` 与 `may_announce_chunk`：已验证 + 已授权 + 未过期 + 清单摘要一致才可公告；仅依赖 Content 清单类型 |
| Media 播放策略 | `falcon/media/playback_policy.hpp` | `priority_for_offset`（当前缺块/预看/预取）与 `select_chunk_source`（清单有效 → 授权 → 缓存 → 源站 → 已验证节点）；仅依赖 Stream 截止时间类型与清单，不持有任何层实现 |

守卫 `scripts/verify_media_layer_boundaries.py` 校验五层 include 方向矩阵、禁止传输/宿主令牌泄漏、基础预设（`sdk-lite`/`mob-lite`/`mob-extended`）不启用媒体，并在 `FALCON_ENABLE_MEDIA=OFF` 且 `FALCON_ENABLE_HLS=OFF` 的基础构建 Ninja 规则中验证零媒体对象与零链接引用。实测：`falcon_media_tests` 7/7、守卫自测 allow 1/1 forbid 7/7；媒体关闭基线构建与媒体开启最小构建守卫各 2/2，相关回归 37/37。

诚实边界：本项交付的是分层契约、清单/策略/公告裁决与基础包独立构建能力；缓存索引持久化、播放器代理与 Swarm 取块分别属于 MED-005/012/023 等后续任务，尚未实现或真机验收。

## MED-002 随机读取语义（2026-12-29）

`falcon/media/random_access_reader.hpp` 新增 `RandomAccessReader`（实现 `IByteSource`），对上游按偏移补读短读并归一结果，状态边界明确：

- **短读 / 超时 / EOF**：同一次 `read_at` 内连续合并上游 `ShortRead`；按总长度裁剪请求，`offset >= total_size` 返回 `Eof`；相对毫秒预算用于本次调用（`0` 表示不允许等待），预算耗尽时已有部分字节返回 `ShortRead`，零字节返回 `Timeout`，`max_short_read_attempts` 防止无限补读。
- **代次取消与并发关闭**：`cancel_pending_reads(g)` 取消 `generation <= g` 的读取；`close()` 使在途与后续读取返回 `Cancelled`。上游返回后再次检查取消/关闭/版本门限，取消或关闭之后到达的迟到字节一律丢弃，不交给调用方。
- **版本变更**：`expected_version` 不匹配或上游报 `VersionChanged` 时透传 `observed_version`。

验证：`libs/media/tests/unit/random_access_reader_test.cpp` 9/9（脚本化上游 + 可注入时钟 + 多线程并发关闭），媒体开启构建的 `MED-001|MED-002` 共 18/18 通过，媒体关闭基线分层守卫 clean。诚实边界：本项验证的是读取器状态机与生命周期契约；真实 HTTP Range 传输、缓存与播放器代理仍属后续任务。

## MED-003 版本化清单目录（2026-12-29）

`falcon/media/versioned_manifest_catalog.hpp` 新增 `VersionedManifestCatalog`，在 `validate_content_manifest` 的边界/摘要校验之上维护 `(content_id, version)` 目录：

- 注册时拒绝范围重叠、缺口、越界、重复索引、空摘要与过期清单；拒绝旧版本回滚（`OlderVersion`）、同版本内容被篡改（`VersionConflict`，按 `manifest_fingerprint` 检测）及同一 `content_id` 换发行方（`IssuerMismatch`）；相同清单重复注册幂等。
- 查询 `find_manifest` / `latest_version` / `is_version_current` 只返回未过期版本；过期版本自动从有效视图消失，不同 `content_id` 相互隔离。

验证：`libs/media/tests/unit/versioned_manifest_catalog_test.cpp` 8/8，媒体开启构建 `MED-001|MED-002|MED-003` 共 26/26 通过，媒体关闭基线守卫 clean。诚实边界：指纹仅用于同版本内容一致性检测，不是加密签名；发行方真实签名与证书链仍属平台授权范围。

## MED-004 分块校验闸门（2026-12-29）

`falcon/media/chunk_verifier.hpp` 新增 `ChunkVerifier` 与 `sha256_hex`（有 OpenSSL 时启用，缺失时返回空串并显式拒绝 `DigestUnavailable`）：

- `verify()` 依次检查清单有效性/未过期、内容与版本匹配、来源是否在授权集合、分块索引、偏移与字节长度、预期摘要存在及 SHA-256 一致，返回具体 `ChunkRejectReason`（`InvalidManifest`/`ExpiredManifest`/`UnknownChunk`/`SourceNotAuthorized`/`WrongLength`/`DigestMismatch`/`DigestUnavailable`/`MissingExpectedDigest`）。
- `submit()` 仅对完全通过的分块登记「已验证」；任何拒绝都会撤销该分块先前的验证状态并累加拒绝计数。`is_deliverable_to_player()` 与 `may_announce()` 只检查已验证且未过期的分块，公告还需显式分享授权，因此错误块既不交给播放器，也不进入节点公告。

验证：`libs/media/tests/unit/chunk_verifier_test.cpp` 8/8（含 SHA-256 已知向量、摘要篡改撤销、错误长度/未授权来源/过期清单/身份不匹配），媒体开启构建 `MED-001..MED-004` 34/34 通过，媒体关闭基线守卫 clean。诚实边界：校验对象是已提交的分块字节与来源标识，真实网络传输与播放器会话代理仍属 MED-012 等后续任务。

## MED-005 缓存索引与恢复（2026-12-29）

`falcon/media/indexed_byte_cache.hpp` 新增 `IndexedByteCache`（实现 `IByteCacheStore`）：

- 写入先落 `<encoded-key>.part` 暂存文件；`commit_verified_chunk` 核验长度与 SHA-256 后才重命名为 `<encoded-key>.chunk` 并追加带 FNV-1a 校验的 `cache-index.journal` 行（`V`/`P`/`U` 分别记录验证、pin、unpin）。暂存摘要不符则删除暂存并返回失败，`abort_write` 可主动撤销。
- `recover()` 按行重放日志并截断无换行的撕裂尾行（`truncated_tail_bytes`），丢弃校验失败行（`rejected_records`），再逐块复核磁盘文件长度与 SHA-256；任何缺失、缩短或损坏块都不会进入已验证视图，`has_verified_chunk` 同时检查索引与磁盘文件。

验证：`libs/media/tests/unit/indexed_byte_cache_test.cpp` 8/8（暂存不可见、坏摘要撤销、pin/unpin 重开保持、撕裂尾行截断、截断块文件不暴露、坏校验行拒绝、多块隔离），媒体开启构建 `MED-001..MED-005` 42/42 通过，媒体关闭基线守卫 clean。诚实边界：日志为本机简单追加索引，不含配额、淘汰策略或跨机器共享；这些属于 MED-014 等后续任务。

## MED-006 截止时间调度与遥测（2026-12-29）

`falcon/media/playback_scheduler.hpp` 新增 `PlaybackDeadlineScheduler`：

- `decide(manifest, tick)` 根据播放游标、请求偏移、已缓冲字节、帧截止时间和后台下载并发估算（`background_bytes_per_tick`）裁决 `FetchCurrentHole` / `FetchLookahead` / `DeferToBackground` / `Prefetch` / `None`；当前缺块始终最高优先，后台负载过大或缓冲余量不足时标记 `deadline_at_risk` 并把本次取块预算提到完整 `deadline_ms`，预取让位于播放。
- `record_stall_start` / `record_frame_arrival` 以注入时钟记录 `PlaybackTelemetry`（首帧相对会话启动耗时、帧数、卡顿次数、累计与最大卡顿时长），重复卡顿开始不重复计数。

验证：`libs/media/tests/unit/playback_scheduler_test.cpp` 7/7，包含确定性 40 tick 轻/重后台并发模拟（背景 0 vs 8192 字节/tick，比较截止时间风险计数并测量首帧与 20 ms 卡顿），媒体开启构建 `MED-001..MED-006` 49/49 通过，媒体关闭基线守卫 clean。诚实边界：并发压力与首帧/卡顿为确定性模拟测量，不等于真实播放器解码或真实网络拥塞下的实测值。

## MED-007 账号与应用隔离（2026-12-29）

`falcon/media/media_access_policy.hpp` 新增 `MediaAccessRegistry`：授权按 `(tenant_id, account_id, app_id, content_id)` 四元组精确登记，`may_read` / `may_upload` / `may_share_to_swarm` 独立裁决。空身份字段、空 `content_id`、含 `*` 的通配内容与零过期时间均在登记时拒绝；查询对跨租户、跨账号、跨应用、跨内容、过期授权和撤销授权分别返回 `NoMatchingGrant` / `ExpiredGrant` / `NoReadGrant` / `NoUploadGrant` / `NoShareGrant` / `InvalidIdentity`。支持单内容撤销与按账号跨应用级联撤销。

验证：`libs/media/tests/unit/media_access_policy_test.cpp` 7/7，媒体开启构建 `MED-001..MED-007` 56/56 通过，媒体关闭基线守卫 clean。诚实边界：注册表为进程内授权裁决，真实账号体系令牌校验与服务端策略下发仍属 SDK 授权任务（SDK-013～SDK-019）。

## MED-008 独立 Swarm 客户端（2026-12-30）

`falcon/media/media_swarm_client.hpp` 提供与 rendezvous 线协议兼容的独立客户端：`MediaSwarmIdentity` / `generate_media_swarm_identity()`（OpenSSL EVP Ed25519）、两步 challenge 注册、`heartbeat` / `unsubscribe` / `query_sources` / `announce_chunk` / `retract_chunk`，签名 payload 为 `method + "\n" + nonce + "\n" + sha256_hex(canonical_params)`。传输由 `MediaSwarmTransport` 注入，可选 `<falcon/media/media_swarm_transport.hpp>` 提供 libcurl HTTP 实现，宿主也可替换自有传输并完全避开 libcurl。`announce_chunk` 在发 RPC 前调用 `may_announce_chunk()` 闸门，未验证、未授权、过期或与清单摘要不符的分块一律不发往网络；服务端错误码、传输失败与非法 JSON 分别显式传播。

构建目标 `falcon_media_swarm_client`（`Falcon::media_swarm_client`）只在媒体开启且 OpenSSL/nlohmann_json 可用时构造，仅依赖 `falcon_media`、`nlohmann_json`、`OpenSSL::Crypto` 与可选 `CURL::libcurl`，不链接 daemon、rendezvous 服务、WebSocket 协议层、核心引擎或 Qt。

验证：`libs/media/tests/unit/media_swarm_client_test.cpp` 7/7（真实 Ed25519 验签、注册两步挑战、未注册拒绝、摘要格式、公告闸门、服务端错误/传输失败/坏 JSON、撤回与注销清会话、会话过期重注册）；`scripts/verify_media_swarm_client.py` 自测 allow 1/1、forbid 5/5，静态边界与线协议一致性 clean；独立源码树外消费工程仅链接 `Falcon::media_swarm_client`，对 Python 回环 HTTP rendezvous 完成 7 次 RPC（4 次闸门拦截不产生 HTTP 请求），服务端用 OpenSSL 逐条验签，链接闭包无 daemon/core/Qt/swarmd 目标。诚实边界：客户端仅覆盖 JSON-RPC 查询与公告基本链路，不含 WebSocket 增量通知订阅、relay 数据面与真实多机 Swarm 部署；这些仍属后续项。

## MED-009 部分区间共享与撤回（2026-12-30）

`falcon/media/partial_share_manager.hpp` 新增 `PartialShareManager`：仅在清单有效且未过期、`ChunkVerifier::may_announce` 已验证、`MediaAccessRegistry::check_share` 明确授权、且策略允许部分区间时，才通过 `MediaSwarmClient::announce_chunk` 公告该分块的精确 `[offset, offset+length)` 与分块 SHA-256（绝不把整文件内容摘要当成部分区间摘要）。公告成功后登记活动区间与 LRU 序号；`retract_range`（缓存淘汰）、`evict_oldest`（容量淘汰）、`sweep_expired_or_revoked`（过期/失去验证/撤销分享授权）均主动调用 `retract_chunk` 撤回公告。撤回 RPC 失败时保留活动条目并累计失败计数以供重试，不误报已撤回。

验证：`libs/media/tests/unit/partial_share_manager_test.cpp` 6/6（未验证/未授权/禁用部分区间/过期/越界零 RPC 拒绝、仅公告已验证分块摘要、单区间与 LRU 淘汰撤回、过期/撤销/验签撤销清扫、撤回失败保留重试）；`scripts/verify_media_swarm_client.py` 的独立源码树外消费工程增加真实 HTTP 部分区间公告与淘汰撤回（共 9 次 RPC，服务端 OpenSSL 逐条验签），自测与静态边界 clean；媒体开启构建 `MED-001..MED-009` 标签 71/71 通过。诚实边界：淘汰触发由宿主调用，尚未接入 `IndexedByteCache` 的真实淘汰回调或真实多节点 swarmd；这部分集成仍属 MED-014/后续部署范围。

## MED-010 源选择与回源（2026-12-30）

`falcon/media/source_arbiter.hpp` 新增 `MediaSourceArbiter`：登记 Cache/CDN/Origin/SwarmNode 候选（授权、可用、过期、基础延迟与吞吐），按 `authorized && available && !expired && !demoted` 过滤，以 EWMA 延迟 + 按分块字节估算的传输时长 + 角色偏好评分选择最优源（本地已验证缓存优先，小分块倾向低延迟 CDN，大分块倾向高吞吐节点）。`record_outcome` 依据实测延迟/字节更新 EWMA，并把慢响应（超过 `slow_threshold_ms`）、断线或超时/连续失败的非源站降权；此后 `select` 明确回退到 Origin，返回 `origin_fallback=true` 与 `SlowSource`/`Disconnect`/`Timeout`/`SourceUnavailable` 原因，快速成功后可解除降权恢复该源。

验证：`libs/media/tests/unit/source_arbiter_test.cpp` 9/9（缓存优先、CDN 与节点按分块大小切换、慢响应/断线/超时回源、快速成功恢复、非法/过期候选过滤、无可用源拒绝），媒体开启构建 `MED-001..MED-010` 标签 80/80 通过，独立宿主安装前缀回环 HTTP 运行时与链接闭包复核 clean。诚实边界：评分与延迟为注入式测量，不是真实 CDN 网络或多机 Swarm 实测；真实网络切换仍属 MED-013 及后续部署范围。

## MED-011 连续跳转与迟到回调（2026-12-30）

`falcon/media/seek_prefetch_coordinator.hpp` 新增 `SeekPrefetchCoordinator`：每次跳转递增代次、按 `prefetch_window_bytes` 划定 `[start, end)` 窗口并取消旧代次全部预取票据；`issue_prefetch` 只为当前代次且位于窗口内的区间发票据，`complete_prefetch` 同时校验票据有效性、代次、窗口、未取消状态与长度，任何迟到、重复或错位回调都被丢弃并计数，绝不交付播放器或写入缓存。`cancel_all` 使当前代次失效；同偏移重复跳转保持幂等；状态访问与回调均受同一互斥量保护。

验证：`libs/media/tests/unit/seek_prefetch_coordinator_test.cpp` 8/8（连续跳转取消旧票据、同代次越窗回调丢弃、窗口内按票据一次性交付、cancel_all 与新代次恢复、幂等跳转、50 次快速跳转仅最后代次有效、越界跳转拒绝、多线程迟到回调零错位交付），媒体开启构建 `MED-001..MED-011` 标签 88/88 通过。诚实边界：协调器管理代次与交付闸门，尚未接入真实 HTTP Range 请求取消或播放器回调栈；这些属 MED-013 范围。

## MED-012 HTTP Range 会话验证（2026-12-30）

`falcon/media/http_range_session.hpp` 新增 `MediaHttpRangeSession`（`MediaHttpSessionConfig`、`MediaHeadInfo`、`MediaRangeRequest`、`MediaRangeResult`、`MediaHttpStatus`），在 libcurl 可用时编入独立目标 `Falcon::media_swarm_client`，不依赖 Daemon、Qt 或核心引擎。`head()` 使用 `X-Falcon-Session` 请求头，读取 `Content-Length`、`Accept-Ranges` 和规范化 `ETag`（剥离 RFC 9110 的 `W/` 前缀与成对引号）；`get_range()` 给 `CURLOPT_RANGE` 传原始 `start-end` 字节规格（由 libcurl 补 `bytes=` 前缀），只接受 `200` 或 `206` 且 206 的 `Content-Range` 起止、总量与返回字节数必须完全匹配，416 解析 `bytes */total` 得到完整文件长度，401/403 记为 `SessionExpired` 并累加过期计数，绝不把过期响应或错误区间当成有效数据。

验证：`libs/media/tests/unit/http_range_session_test.cpp` 3/3（缺 URL、零长度与溢出 Range、会话 ID 更新与计数初态）；`scripts/verify_media_swarm_client.py` 扩展 Python 回环代理与独立源码树外消费工程，实测 `HEAD` → `Range: bytes=0-63` / `bytes=1000-1127` 两次 206 → `bytes=4096-4111` 触发 416 → 会话过期后 401，状态序列与返回体长度全部匹配，并与 9 次真 Ed25519 验签 Swarm RPC、4 次零 HTTP 闸门拦截及链接闭包 clean 同时通过；媒体开启构建 `MED-001..MED-012` 标签 93/93 通过，含新增 `MED-012.HttpRangeSelfTest` 与 `MED-012.HttpRangeStaticGuard`。诚实边界：代理为本地 Python 回环 mock，验证的是协议与状态机契约，不是真实 CDN/播放器会话隧道；与 `SeekPrefetchCoordinator` 的真实请求取消联动仍属 MED-013 范围。

## MED-013 播放与下载缺块合并（2026-12-30）

`falcon/media/chunk_request_coalescer.hpp` 新增 `ChunkRequestCoalescer`：按 `(content_id, content_version, chunk_index)` 合并 `ChunkRequestor::Playback` 与 `ChunkRequestor::Download` 对同一缺块的需求。首个请求成为 leader 并调用注入式 `FetchFn` 向上游取一次；在途同键请求登记为等待者阻塞在同一条件变量上，成功后共享同一字节结果，失败则共享同一错误且不缓存；成功的字节结果进入有界缓存（默认 64 项）以覆盖播放先行、下载随后请求同一块的顺序重复，宿主在块淘汰或版本变更时调用 `invalidate()` 强制重取。`cancel()` 中止在途 leader 并唤醒全部等待者返回 `cancelled`，后续需求可发起新一次上游请求；`upstream_request_count`、`coalesced_waiter_count`、`cache_hit_count` 与 `participants` 提供可观测证据。

验证：`libs/media/tests/unit/chunk_request_coalescer_test.cpp` 7/7（顺序播放+下载单次上游、8 线程播放/下载并发单次上游、不同分块/版本/内容不合并、取消后重试、上游失败共享与重试、缓存失效与上限淘汰、5 键 50 线程压力每键仅 1 次上游），媒体开启构建 `MED-001..MED-013` 标签 100/100 通过。诚实边界：合并发生在同一 `ChunkRequestCoalescer` 实例内，多进程或多实例部署需外部去重；本组件不直接取消底层 HTTP Range 连接，leader 取消后由注入式 `FetchFn` 负责中止实际请求。

## MED-014 配额、离线固定与淘汰（2026-12-30）

`falcon/media/media_quota_manager.hpp` 新增 `MediaQuotaManager`：按字节容量管理缓存分配，支持 `pin()` / `unpin()` 离线固定、`touch()` 更新 LRU 顺序、`evict_lru(target)` 显式淘汰与 `set_capacity()` 容量收缩。`reserve()` 先做无副作用的淘汰可行性预演：仅当淘汰最旧未固定分配后能满足新请求时才执行淘汰并分配；否则返回 `MediaQuotaReservation{granted=false, decision=InsufficientSpace, required_bytes, available_bytes, pinned_bytes, used_bytes, evicted_owners}`，明确告知空间不足原因且零淘汰、零分配。容量收缩低于已固定总量时返回 `pinned_limit_exceeded` 并保持原容量。

验证：`libs/media/tests/unit/media_quota_manager_test.cpp` 8/8（容量记账、空间不足零副作用明确返回、LRU 淘汰与 touch 排序、离线固定不被淘汰并报告固定阻塞量、解除固定后可淘汰、非法请求零副作用、显式 LRU 淘汰保护固定项、容量收缩尊重固定下限），媒体开启构建 `MED-001..MED-014` 标签 108/108 通过。诚实边界：本组件是缓存配额裁决原语，尚未接入 `IndexedByteCache` 的真实磁盘容量探测与淘汰回调（属后续集成范围）。

## MED-015 凭据无关的播放遥测（2026-12-30）

`falcon/media/playback_telemetry.hpp` 新增 `MediaPlaybackTelemetry` 与 `MediaPlaybackMetrics`：记录首帧耗时 `first_frame_ms`、重缓冲 `rebuffer_count`/`total_ms`/`max_ms`、跳转 `seek_count`/`total_ms`/`max_ms`、按 `ChunkSourceKind` 统计的缓存命中字节、回源字节、Swarm 字节、缓存未命中字节、`origin_fallback_count` 与 `cache_hit_ratio()`。接口只接受数值时长/字节与受约束的 `ChunkSourceKind` 枚举，不接受 URL、请求头或任意字符串；`export_json()` 输出固定数值模式，并在检测到 `token`/`password`/`authorization`/`cookie`/`bearer`/`http(s)://` 等凭据类文本时返回空串（fail closed）。

验证：`libs/media/tests/unit/playback_telemetry_test.cpp` 7/7（首帧与重置、重缓冲、跳转、回源与命中比、空指标、纯数值 JSON 导出与凭据扫描、凭据检测正反例），媒体开启构建 `MED-001..MED-015` 标签 115/115 通过。诚实边界：凭据防护基于禁止自由文本输入与关键字 fail-closed 扫描，不替代完整日志脱敏审计；真实播放器与网络事件源接入仍属后续集成范围。

## MED-020 HLS/DASH 清单、码率与分片版本隔离（2026-12-30）

`falcon/media/adaptive_stream_catalog.hpp` 新增 `AdaptiveStreamCatalog`：按 `(format, content_id, manifest_id, manifest_version, bitrate_bps, chunk_version, chunk_index)` 生成十六进制编码的隔离 `cache_key` 与 MED-013 `ChunkKey`，拒绝旧清单版本、未知变体和越界分片；分片准入前仍调用 MED-007 `MediaAccessRegistry` 的 `check_read`/`check_share`，不绕过原授权流程。验证：`libs/media/tests/unit/adaptive_stream_catalog_test.cpp` 8/8（`MED-020` 标签），媒体开启构建联合 103/103 通过。契约与诚实边界见 `docs/design/adaptive-stream-isolation.zh.md`。

## MED-021 下一首预加载与切歌释放（2026-12-30）

`falcon/media/next_track_prefetch.hpp` 新增 `NextTrackPrefetchCoordinator`：仅预加载队列中的下一首，按 `prefetch:<track>` 在 MED-014 `MediaQuotaManager` 中预留有界配额；切歌或替换队列时递增代次、释放全部过期预加载读取与配额并丢弃在途过期取块，成功后由 `take_prefetched()` 转移配额所有权。验证：`libs/media/tests/unit/next_track_prefetch_test.cpp` 8/8（`MED-021` 标签），媒体开启构建联合 111/111 通过。契约与诚实边界见 `docs/design/next-track-prefetch.zh.md`。

## MED-023 私有 Swarm 多应用同摘要隔离（2026-12-30）

`falcon/media/private_swarm_isolation.hpp` 新增 `PrivateSwarmIsolationGate`：按精确 `(tenant, app, swarm)` 作用域与十六进制编码隔离键登记/解析已验证分块公告，公告须经 MED-001 `may_announce_chunk()` 与 MED-007 `check_share()`，解析须经 MED-007 `check_read()`；同摘要跨应用、跨租户、跨 Swarm 均返回 `no_scoped_source`，同 `(tenant, swarm)` 节点不得绑定两个应用。验证：`libs/media/tests/unit/private_swarm_isolation_test.cpp` 8/8（`MED-023` 标签），媒体开启构建联合 119/119 通过。契约与诚实边界见 `docs/design/private-swarm-isolation.zh.md`。

## MED-024 独立视频与音乐集成示例（2026-12-30）

`examples/media_playback_modes/media_modes_demo.cpp` 与 `scripts/verify_media_modes.py` 提供直连、已验证缓存回放、按应用作用域隔离的 Swarm 协作三种模式的确定性对比，覆盖 video 与 music 两个 profile；实测 Windows 报告见 `docs/performance/media-mode-comparison.json`。验证：`ctest -L MED-024` 3/3（自测 allow 1/1、forbid 6/6、示例运行与报告守卫）。契约与诚实边界见 `docs/design/media-playback-modes-example.zh.md`。

执行状态见[媒体专项](../../todo.md#媒体与内容分发规划)。最小验证以获准的普通 HTTP 点播文件为范围，直播、系统后台传输和跨应用共享分别验收。
