# Falcon 下载核心架构与演进

[整体架构](architecture.zh.md) · 跨设备协作由应用层组合下载引擎与 `Falcon::connects`，本机下载无需互联库。

[完成记录](../../features.md#下载核心重构) · [当前治理任务](../../todo.md#架构治理) · [SDK 提案](sdk-platform.zh.md)

要查看当前可独立安装的库、链接依赖和拆库建议，请先读[下载库分层与独立使用](download-libraries.zh.md)。

[产品基线](core-v1.zh.md) · [桌面流程](function-plans/01-download.zh.md) · [多源分片](p2sp-segmented-pull.md) · [设备互联](function-plans/03-devices.zh.md#f09) · [架构审查](architecture-review.md)

核心负责把下载请求变成可恢复、可验证的本地结果。普通 URL 在没有账号、发现服务器、其他设备或区块链组件时仍可单独下载。首轮优先统一任务控制、资源预算和完成判定，协议接口和实现可直接重写。

## 1. 当前一条任务怎么运行

| 路径 | 已有实现 | 演进时要保留的行为 |
|---|---|---|
| 创建 | [DownloadEngine](../../libs/core/src/download_engine.cpp) 通过注册表选处理器，分配或恢复任务 ID，设置输出路径并持有 `OutputReservation`；预留检查目标冲突并创建同目录 `.falcon.tmp`，再交给任务管理器 | 一个任务持有目标写入权；移除、回收或引擎关闭后释放预留，临时数据可留给恢复流程；最终发布仍由后续统一提交阶段负责 |
| 定位写入、范围登记与恢复对账 | [PositionedOutput](../../libs/core/include/falcon/positioned_output.hpp) 对临时文件执行线程安全的 offset 写入，并合并已写区间；`written_bytes()` 只计算唯一字节，不把文件已有长度/预分配空间当作进度。[SegmentStore](../../libs/core/include/falcon/segment_store.hpp) 将已完成范围的提交固定为“写数据 → 文件 durable flush → 持久化范围记录”。P2SP 恢复还需同时验证内容版本、范围计划与临时文件长度，任一已登记范围未被文件覆盖就整体清除位图 | 协议会话可将乱序分片写入同一临时输出；恢复元数据不能领先于数据。已接入 P2SP 多源分片路径；后续 DLC-048 再统一其他下载路径 |
| 调度 | [TaskManager](../../libs/core/src/task_manager_impl.hpp) 按优先级入队；每次尝试由注册表中的 `ITransferProtocol` 或 handler 的 `ITransferSessionProvider` 创建会话。缺少 provider、返回空会话或创建异常均使本次尝试失败，不回退到旧 `download()`；原生会话通过代次事件门和写屏障回报状态 | 任务并发与单任务连接数分别控制；会话暂停收尾不得覆盖已排队的新代次 |
| HTTP 选路 | [HttpHandler](../../libs/protocols/plugins/http/http_handler.cpp) 获取文件信息并调用 [TransferPlanner](../../libs/protocols/include/falcon/pull/transfer_planner.hpp)，再选择多源、单源范围或单流 | 默认关闭多源；规划器纯函数返回执行方式和原因，单源分段要求启用续传、服务端支持、长度超过最小分段值且连接数大于 1 |
| HLS 执行 | [HlsTransferSession](../../libs/protocols/plugins/hls/hls_transfer_session.cpp) 下载并轮询播放清单，按媒体序列增量调度片段，允许片段并发返回；结束后按清单顺序合并并通过 `OutputCommitter` 发布 | 直播清单按目标时长轮询；暂停/取消会停止当前请求并阻止下一次清单请求。HLS 处理 `.m3u8`，DASH 点播由[独立处理器](../../libs/protocols/plugins/dash/dash_plugin.cpp)处理。两者受同一构建开关控制，默认关闭 |
| HTTP 连续流 | [StreamReader](../../libs/protocols/include/falcon/http/stream_reader.hpp) 按顺序把传输块交给输出 sink；禁用续传、单连接、非 P2SP 下载由原生 `HttpStreamTransferSession` 执行，并经统一预算、写屏障、完整性验证和 `OutputCommitter` 发布 | 不要求预先知道 Content-Length；Range、多连接和 P2SP 不走该执行器 |
| HTTP 范围读取 | [RangeReader](../../libs/protocols/include/falcon/http/range_reader.hpp) 将半开区间转成 HTTP Range，并在写入前校验 206、Content-Range 起止与总长及正文长度 | 错位、越界、截断或超长响应不能进入输出；续传收到 200 不追加正文。跨进程复用 HTTP 断点要求同 URL、同长度且匹配强 ETag 或预期 SHA-256；Last-Modified/文件时间不能证明内容身份 |
| 完整性判定 | [verify_download_integrity](../../libs/protocols/src/file_hash.cpp) 统一检查普通文件、预期长度和摘要，并只在有预期摘要且匹配时发布 Passed 验证快照 | 长度或摘要错误不能发布成品；没有预期摘要时结果可完成但不能标记为已验证，且会清除陈旧验证状态 |
| 最终发布 | [OutputCommitter](../../libs/core/include/falcon/output_committer.hpp) 同目录来源直接原子改名；其他目录来源先复制到目标侧临时文件。HTTP 单流、单源分段与 P2SP 共用提交器；提交意图在任务完成状态通知后才清除，恢复核对源与原目标的大小/修改时间 | 已接入 HTTP handler 与 P2SP；daemon 对已完成记录清理遗留意图在 DLC-049 完成 |
| 单源分段 | [SegmentDownloader](../../libs/protocols/src/segment_downloader.cpp) 由[RangePlan](../../libs/protocols/include/falcon/pull/range_plan.hpp)生成连续半开范围；`HttpRangeTransferSession` 以无 `DownloadTask` 的调度器构造运行，并通过 HTTP `RangeReader` 回调执行，进度、预算、写屏障、校验与发布接入会话契约 | 响应可乱序到达；短尾范围不重不漏；重复进度回报按该范围当前字节数覆盖，累计有效进度不超过文件长度。暂停保留可复用分段，合并失败不能报告成功 |
| 多源拉取 | [SegmentedPuller](../../libs/protocols/src/pull/segmented_puller.cpp) 与单源分段共用 `RangePlan` 范围边界；`HttpP2spTransferSession` 调用无任务对象的共用执行入口，承载多源择一与分片、失败重派、动态加源、位图恢复和最终 SHA-256 校验。[daemon](../../apps/daemon/src/daemon/swarm_announcer.cpp) 可注入新来源 | [开关](../../libs/core/include/falcon/download_options.hpp)开启、长度已知、预期 SHA-256 已知且去重后至少两源才进入。新会话的每个数据源持有流租约，接收块经过待写与带宽预算；暂停保留完成位图、取消清除位图，所有新旧路径共享同一个来源调度器。达到[分片阈值](../../libs/protocols/include/falcon/pull/segmented_puller.hpp)才走分片分支，当前默认 8 MiB |
| 重启 | [TaskRecoveryService](../../apps/daemon/src/daemon/task_recovery_service.cpp) 在 SQLite 构建中读取任务记录并恢复 ID；非终态任务重新入队，`Completed` 记录先对账提交意图、普通文件类型和持久化长度 | 只有数据库元数据但没有匹配成品时修正为失败；任务存在、临时文件存在、已验证完整是三种不同事实 |

当前 HTTP 普通流、单源 Range 和 P2SP 多源择一/分片均可通过原生 TransferSession 执行。`SegmentedPuller` 保留旧 `download(DownloadTask, listener, …)` 入口供现有调用方迁移期间使用，但 HTTP 新入口调用 `download_session`，不进入旧任务虚表。HTTP/P2SP 纵向测试覆盖完成、暂停/恢复、取消、失败切源、位图恢复、动态加源、共享预算与输出提交。设备间代取仍属于后续 connects 能力，不能由本地 P2SP 源发现推断为已经支持。

## 2. 目标分层与依赖方向

| 层 | 职责与权威状态 | 明确边界 |
|---|---|---|
| 应用接入 | Desktop、CLI、daemon RPC 将用户操作转成命令，订阅快照与事件 | UI 不写任务数据库，不自行推断完成 |
| 任务控制 | DownloadEngine 作为稳定入口，任务管理器串行处理单个任务的状态、优先级、暂停、恢复、取消与重试 | 每次执行有独立代次，旧回调不能改变新一轮状态 |
| 资源解析与计划 | 解析 URL、清单和协议能力，确认内容版本、可选源、校验要求和回退路径 | 来源建议不能扩大用户授权；未知大小允许顺序下载 |
| 调度与执行 | 分配任务、连接和分片预算，处理超时、换源、慢源和背压；[DataFlowBudget](../../libs/core/include/falcon/data_flow_budget.hpp) 以 RAII lease 约束全局、单任务和单主机活跃流并按权重公平派发；[PendingWriteBudget](../../libs/core/include/falcon/pending_write_budget.hpp) 限制未落盘接收字节并按低水位恢复 | 一个任务只有一个分片调度者；协议自带调度时核心只分配总预算。协议对每条活跃数据流持有一个 lease，连接复用不能免除配额；接收缓冲先预留字节额度，再读取/写入或丢弃后归还 |
| 协议与传输 | HTTP、FTP、BT、HLS 等适配器负责协议交互、协商、读取、取消和错误分类 | 适配器不依赖 Qt 界面、账号、钱包或特定发现服务 |
| 写入、校验与恢复 | 目标节点负责临时文件、范围记录、校验、发布和崩溃恢复 | 每个输出只有一个提交者。只有提交成功才通知任务完成 |

命令自上而下，进度和结果自下而上。核心定义所需接口，应用启动时装配实现。协议插件和存储实现依赖这些接口，核心不反向链接具体插件。发现、设备协作、诊断和未来计价从侧面接入。先在现有库中划分职责，不为每层增加进程或动态库。

### 三种执行方式

| 方式 | 适用范围 | 如何接入 |
|---|---|---|
| 连续字节流 | 未知大小、拒绝 Range、直播等 | 单路读取，按协议能力决定能否恢复，直播按用户停止或流结束收尾 |
| 可寻址分片 | 稳定版本的 HTTP 文件、可信镜像、已持有内容的节点 | 统一调度半开区间 [起点, 终点)，HTTP 适配器转换为含末字节的 Range |
| 协议自主管理 | BT 的 piece 与 peer 调度、HLS 播放清单和媒体段 | 保留协议原生恢复与校验语义，向核心报告进度和结果，避免二次拆分 |

## 3. 已有执行接口与待扩展边界

| 接口 | 当前职责 |
|---|---|
| [DownloadOptions / EngineConfig](../../libs/core/include/falcon/download_options.hpp) | 任务选项、实例级输出工厂、候选源和分片存储注入 |
| [TransferPlanner](../../libs/protocols/include/falcon/pull/transfer_planner.hpp) | 根据来源与协议条件组织执行计划 |
| [TransferSession](../../libs/core/include/falcon/transfer_session.hpp) | 单次执行的参数、预算、取消、写屏障和事件出口 |
| [SegmentStore](../../libs/core/include/falcon/segment_store.hpp) | 已登记区间和恢复所需信息 |
| [OutputCommitter](../../libs/core/include/falcon/output_committer.hpp) | 普通文件发布与重启恢复 |

进一步统一任务意图、持久化版本和系统后台执行时要覆盖已有存储读取。外部控制使用 [Falcon RPC](rpc-contracts.md)。下面列出设计约束，仍需专项回归的部分见[运行时复审](architecture-review-2026-12-27.md)。

## 4. 任务一致性与故障处理

1. **身份分离**。跨节点任务用目标设备 ID 和本地 TaskId 定位。一次启动或恢复再分配执行代次。内容摘要用于识别字节，不能替代任务 ID，同一文件可以有不同输出与权限。
2. **暂停与取消**。停止派发，通知所有执行者，收回写入权限，等待在途写入结束后保存断点。暂停保留数据；取消、删除记录、删除文件分别执行。旧代次的迟到结果禁止写入和发布。
3. **安全续传**。记录长度、可信摘要或强版本标识。恢复先核对版本及临时文件，版本变化则隔离旧数据。Range 返回 200 时禁止追加，206 必须匹配请求范围。无法证明多个来源内容一致时只走原源。
4. **持久性**。先写数据，再在相应持久化边界后登记可恢复范围。预分配文件的长度不能代表完成进度。位图与实际数据冲突时回退到可证明的区间，必要时重新下载。仅整文件摘要可用时，已写入分片仍待最终校验。
5. **提交与恢复**。完整覆盖后按承诺校验，校验失败不得发布。没有可信摘要时仅报告传输完成，不能标为哈希已验证。记录提交意图，优先同卷临时文件原子改名，再持久化完成状态。跨卷先复制到目标卷临时文件。重启检查发布前后状态，避免覆盖用户文件或重复完成通知。
6. **故障分类**。超时、限流和瞬时断线按预算退避；认证失效等待重新授权；磁盘满停止派发；内容不符隔离可疑数据。只有整文件校验失败时不能据此断定某个具体来源作弊。

daemon 使用持久化记录恢复，嵌入式 SDK 可提供自己的存储实现。单次运行由任务控制层决定状态，数据库保存可恢复事实，界面只消费带版本的快照。账号服务不接收普通任务历史、带凭据 URL、Cookie 和本机路径。

## 5. 性能与多设备协作

**跨协议预算**　先按任务权重分配活跃数据流名额和待写字节额度，空闲额度可借用，拥塞时优先给长期等待的任务。核心共享 `BandwidthBudget` 令牌桶，令牌以接收速率补充并由 `global_speed_burst` 限制突发；协议会话必须对实际接收的网络字节扣额，重传同样计费，任务进度只计算唯一有效数据。旧式任务回调接入 `TransferBudgetContext`，目前 HTTP 单源分段中的每条 Range 请求在建连前取得全局/任务/主机租约，回调按待写字节上限和令牌桶分批收取数据，写入或丢弃后释放待写额度；达到总流数或缓冲上限时不会继续扩张数据面。

| 协议 | 活跃数据流计量 | 协议内部限制 |
|---|---|---|
| HTTP | 每个正在接收正文的请求占一个名额，复用连接上的并发流分别计算 | 每主机连接数、复用流上限 |
| HLS | 清单与每条媒体段请求各持有一个流租约；接收 chunk 预留 pending-write 字节，并对真实网络字节扣共享带宽桶 | 播放窗口、预取深度；由 HLS session 直接执行请求，不经过 HTTP handler，不重复计数 |
| BT | 核心不将 peer 映射成通用活跃流；空闲 peer 不占 `DataFlowBudget` 配额，后端显式报告不支持逐流预算 | libtorrent 按 torrent session 限速，peer 上限、请求窗口由原生实现控制；核心提供动态会话限速 |

协议后端无法逐流控制时，显式报告能力限制，按会话限速与缓冲高水位约束，避免把一整个 BT 会话当作一条等价流。BT 当前映射已声明仅支持会话限速、不支持逐流预算和核心待写背压；启用 libtorrent 的构建通过原生 torrent 限速接口应用任务速率，运行期间也读取最新任务限速。HLS 的清单/片段请求直接向共享配额申请租约，字节先占待写额度再落盘。混合压力回归仍由 DLC-057 覆盖。

| 场景 | 谁向源站请求 | 谁最终写文件 | 首版与后续边界 |
|---|---|---|---|
| 本机直接下载 | 本机 | 本机 | 默认路径 |
| 切换到 NAS 创建任务 | NAS | NAS | 远程控制，任务归 NAS，断线不能改为本机执行 |
| 从已有副本取数 | 持有副本的节点只提供已有数据 | 下载目标 | 复用多源路径，设备可达不代表有权读取 |
| 多设备协助同一任务 | 获得授权的设备分别代取区间 | 唯一目标节点 | 已有租约与结果回传实验，产品接入仍需授权与真实网络验证 |
| 任务接力 | 新执行节点接管后请求剩余数据 | 新目标 | 单独设计执行权交接、断点搬迁和旧端停写，切换界面不触发接力 |

**协作示例**　电脑 A 要保存文件，手机 B 有独立网络。A 确认 B 已授权代取，并检查流量、电量和用户设置。A 为 B 分配包含任务代次、内容标识、范围和过期时间的租约，B 只返回对应数据。A 核对范围、租约和可用摘要后写入。B 断线则过期重派，旧结果丢弃。首轮仅支持来源允许转交且有可信内容摘要的资源，不传递浏览器 Cookie 或账户令牌。

同一出口下新增设备可能只增加回传开销。以目标端最终有效吞吐为准，扣除重复流量、设备回传与校验成本。共用瓶颈或收益不足时停止分派新租约，保留本机路径。

### 代取租约与崩溃恢复（未来）

目标节点持有唯一写权限。每次派发记录任务、执行代次、内容版本、区间、助手和唯一租约 ID。到期由目标端单调时钟判断。助手报告有效进度时才可申请有限续期，目标端重新检查授权和总时限，超时后分配新 ID。

回传先进入隔离缓冲，写入前原子检查有效租约和区间状态。重复结果仅确认一次，过期、撤权和旧代次结果丢弃。目标重启时生成新代次，所有旧租约失效，只恢复已持久化且核验通过的区间，其余重派。助手重启不自动续租。测试覆盖写入后未记账、记账后未确认、断线重派与迟到回传竞争。

## 6. 未来能力的接入边界

| 能力 | 接入位置 | 启用条件与回退 |
|---|---|---|
| HTTP/2、HTTP/3、QUIC | 传输适配器 | 按构建能力和实际协商选择，区分流数与连接数。阻断 UDP 时允许回到可用的 HTTPS 路径 |
| P2SP、DHT、PCDN | 来源发现与独立供给服务 | 发现只返回候选源。上传、缓存、空间配额和带宽贡献需单独启用，不默认公开已下载内容 |
| IPFS 内容读取 | 内容解析与原生块校验 | 由适配器处理 CID、块图与文件重建。不能把任意 CID 当作整文件 SHA-256 |
| 长期存储服务 | 独立存储模块 | 保存期限、复制、证明和履约不由一次下载完成事件承担 |
| 资源定价与收益 | 独立激励模块 | 用户明确选择后才可引入付费来源。报价或授权失效时停止该来源，保留获准的免费路径，禁止自动扣费 |

详见[资源服务协议](resource-provider-protocol.zh.md)和[激励与结算](incentives-future.zh.md)。首版不采集结算凭证，不要求用户注册，不将好友关系作为来源可信度。

## 7. 回归入口与下一步

DLC 系列实现和验收见[完成记录](../../features.md#下载核心重构)。[HTTP 复测](../performance/http-baseline-post-refactor-2026-12.md)、[应用切换验收](../performance/app-switch-acceptance-2026-12.md)和[设备代取评估](../performance/delegated-fetch-assessment-2026-12.md)保留原始测试条件。后续优先检查状态提交、恢复与停机，再推进跨平台接入。

**回归入口**　[引擎测试](../../libs/core/tests/unit/download_engine_test.cpp)、[HTTP 边界测试](../../libs/protocols/tests/unit/http_handler_edges_test.cpp)、[单源分段测试](../../libs/protocols/tests/unit/segment_downloader_test.cpp)、[多源拉取测试](../../libs/protocols/tests/unit/segmented_puller_test.cpp)。

**性能记录**　同一资源、缓存状态和并发条件下重复对照，记录完成时间中位数与 P95、有效字节每秒、重传比例、CPU、峰值内存、磁盘写入量和恢复后重复下载量。分别测试低延迟局域网、高延迟丢包、限速源和慢磁盘。根据基线确定回归阈值，不预设协议升级或增加设备一定提速。
