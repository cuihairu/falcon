# 设计：V1 数据面分段多源拉取（P2SP-S3-000）

> Status: 设计定稿，待评审（2026-12-08 立项）。评审通过后开工 P2SP-S3-001。
> 总依据：**2026-12-08 用户令「把距离完整产品的功能都立项 / 立项实现分片加速」**。
> 上位设计：[../developer/p2sp-network.md](../developer/p2sp-network.md)（下称 P2SP 设计）——
> §6.3 消费端强制校验、§10.3 by-sha256 数据服务（Range 已预留）、§10.4 源零特权、
> §12 分期里程碑、§13 红线与缓办表。
> 范围行：todo.md P2SP-S3-000..005。本文与 account-service.md 互不重叠。

## 0. 目标与边界

**一句话**：在**进程内 V1 libcurl 数据面**上加「同一 sha256 多源」能力——先多源择一（S3-1），再真分片并发（S3-2），再分片级换源与动态加入源（S3-3）。今日现状：单 V1 libcurl 引擎，`http_handler.cpp:160-170` 的分段判定（`use_segments`）只对**同一 URL** 开多连接，多源聚合不存在——这正是 P2SP 设计 §17「multi-source mirror segmentation / segment-level source switching are not enabled today」的未启用项，本文将其启用。

**边界（拍板）**：

| 项 | 定案 | 依据 |
|---|---|---|
| aria2 RPC 后端 | **不改**。自带多连接/多源语义（aria2 原生 `--max-connection-per-server`），在其上叠加自家分片是重复造轮子，且引入后端行为分叉 | todo P2SP-S3-000 行明文「aria2 后端沿用其自身多连接语义不重复造」 |
| 分段哈希树 | **V1 不做**。完整性只靠消费端整文件 sha256 终验（P2SP 设计 §6.3 复用） | 分段树要求 announce 面新增 per-segment 哈希字段（§8.3 announce params 结构变更），牵动 swarmd 线协议与全部既有节点——成本远超 V1 收益；见 §4 |
| 分片大小 | 8 MiB 固定，尾片≤8 MiB；文件 <8 MiB 不启用分片路径 | 太小则分片管理开销占比高、Range 请求数暴涨；太大则换源粒度粗。8 MiB 是 S3-2 起步拍板值，S3-3 落地后可调（配置面，§7） |
| mDNS / 多群组 | **不属本设计**。S3-004/005 独立触发行，触发条件见 P2SP 设计 §13 缓办表 | 拉取器只消费查询结果，不关心源从哪来 |
| 信令 | 不做信令面改动。源获取=任务启动/刷新时 `falcon.swarm.query` + WS `falcon.swarm.onResourceAdded`（既有通道） | P2SP 设计 §8.4/§8.5 已定义；拉取器是纯消费方 |

分期总览（对齐 todo 验收行，详见 §8）：**S3-1** 多源择一（单连接、测速择优、失败切换）→ **S3-2** 真分片并发（8 MiB 分片 + 尾片流水线 + 位图持久化）→ **S3-3** 分片级换源 + 动态加入源。

## 1. 架构

### 1.1 与现有引擎的并列关系

```
http_handler（libs/protocols/plugins/http/http_handler.cpp）
  download(task)
    ├─ 源聚合：SourceAggregator（新）                    ← 改动点①
    │    swarm query + 任务 URL + metalink mirrors → 源池
    ├─ use_multi_source = 源池去重后 ≥2 且 size 已知     ← 判定改造
    ├─ use_multi_source == false
    │    └─ 既有路径原样：download_single / download_segmented
    │         （单源语义、SegmentDownloader 多连接，均不动）
    └─ use_multi_source == true
         └─ SegmentedPuller（新，S3-1 起为单连接择优形态）
```

- **启用条件**：任务带已知 sha256（P2SP 设计 §6.4 三轨：metalink / sidecar / 完成后派生——前两轨才是「下载中可查」），且查询聚合出 **≥2 个可用源**。单源（含查询为空、查询失败）一律回落既有路径。拍板依据：P2SP 设计 §11「swarm 是增强不是依赖」的退化铁律，本设计是其数据面延伸——保底行为必须字节级等于现状。
- **并列不侵入**：`SegmentDownloader` 及其全部测试不动。SegmentedPuller 是新的并列类（落位 `libs/protocols/src/pull/segmented_puller.cpp` + `include/falcon/pull/segmented_puller.hpp`），与 SegmentDownloader 只共享 curl easy 封装与进度回调形态，不共享调度状态。
- **选源归一**：swarm 节点源 `addr` → `http://<addr>/by-sha256/<hex>`（P2SP 设计 §10.4 既定映射），mirror url 源直接入池。**同池竞争，零特权**（P2SP 设计 §10.4/§6.3：swarm 源与任何 mirror 待遇相同——坏源同命运，见 §4）。`direct:false` 节点源在聚合层即滤除（§5.2 规则 3 既有约定），其 R2 mirror URL 照常入池。
- URL 去重键 = 规范化（scheme+host+port+path，去 query/fragment——announce 面已做 query/fragment 一刀切过滤，P2SP 设计 §16.1，此处兜底同规则）。

### 1.2 源池模型

```cpp
struct PullSource {
  enum class Kind { SwarmNode, MirrorUrl };
  Kind kind;
  std::string url;              // 归一化后的拉取 URL（节点源已展开 by-sha256 形式）
  std::string origin;           // 可追溯：node_id 或 announce url（日志/淘汰展示用）
  bool accept_ranges;           // mirror 源来自 R2 元数据；节点源恒 true（数据服务 §10.3）
  // 运行期统计（EWMA）
  double ewma_bytes_per_s = 0;  // 指数加权：ema = α*x + (1-α)*ema，α=0.3，样本=单次传输会话均速
  int consecutive_failures = 0;
  bool ejected = false;         // 慢源/坏源淘汰（§3）
};
```

- 源池在任务生命周期内可变：S3-1 只增删不改结构；S3-3 支持 WS `onResourceAdded` 动态注入（§3）。
- 源池成员资格不受「是谁公告」影响——只看运行期表现。零特权的调度面表达：评分、淘汰、重派逻辑对 `kind` 不可见。

### 1.3 分片调度器

- **分片粒度**：8 MiB 固定切分，尾片 = 余数。分片表 = 位图（`std::vector<std::atomic<uint8_t>>`：0 待取 / 1 进行中 / 2 完成 / 3 失败待重派）。
- **每源并发上限**：S3-2 起每源同时 2 分片（配置 `pull.per_source_concurrency`，默认 2）；总连接数上限 = 源数 × 2，另受任务既有 `max_connections` 总闸约束。
- **测速评分**：EWMA 均速为唯一排序键；无样本源（新源）初始评分 = 当前池内中位数（不奖励也不惩罚未知源）。测速不单独发探针请求——**以实际分片传输的会话均速为样本**（S3-1 的「测速择优」= 头部 Range 探测请求拿到首字节时延 + 首 256KB 均速，作为首个样本；S3-2 起样本自然积累）。
- **慢源淘汰阈值**：连续 2 个分片会话均速 < 池内最快源均速的 20%，或单分片超时（默认 60s 无字节进展，按 8 MiB @ 128KB/s 下限折算）→ `ejected=true`，本任务不再派片；任务级保留观察期（120s）后允许复活重试一次（网络抖动容错）。淘汰只影响本任务，不写全局黑名单（P2SP 设计 §17.3 已定「repeat bad source 全局黑名单」为 Stage 3 评估项，本设计不越界）。
- **派片策略**：最快可用源优先；同源并发上限到达则轮转次优；尾片（<8 MiB）在主分片全部派完后流水线补位——先派给最快源，避免尾片成为收尾瓶颈（S3-2 验收「速率不低于单源最快」的关键）。

## 2. 换源语义

| 事件 | 行为 | 升级路径 |
|---|---|---|
| 分片传输失败（curl 错误 / HTTP ≥500 / 连接断） | 分片标 3（失败待重派）→ 立即重派**其他**可用源（不含刚失败源）；失败源 `consecutive_failures+1`，达 2 次 ejected | — |
| 分片超时（60s 无字节进展） | 同失败路径；源计一次失败 | — |
| 源返回 206 以外的 Range 应答（200/416 等） | 该源 `accept_ranges=false`：S3-2 降级为「该源只准持有 1 个分片连接」（串行取片），不 ejected——Range 不可用不等于源坏 | — |
| HTTP 4xx（403/404/410） | 源 ejected（URL 失效类，重试无意义） | — |
| 分片重试上限（单分片累计 5 次尝试） | **任务级失败**，走既有任务失败语义（NetworkException → TaskStatus::Failed），位图保留（可续） | — |
| 池内全部源 ejected / 全源失效 | **回落单源串行**：取剩余待取分片按序从「最不坏」源逐个拉（ejected 源按复活观察期轮询），行为收敛为「慢的单连接下载」 | 保底不比现状差（现状本来就是单源串行重试） |

拍板依据：换源粒度=分片（不是字节流中断重连），重试预算分两级（分片级 5 次 → 任务级失败），与既有 `options.max_retries` 指数退避语义同构（http_handler.cpp:384-392 既有形态），任务失败口径不变——UI/CLI/桌面不需要学习新的失败形态。

## 3. 动态加入源（S3-3）

- 触发：任务进行中收到 WS `falcon.swarm.onResourceAdded` 且 sha256 匹配（P2SP 设计 §8.5 既有通知；§12 Stage 3 deferred 的 "dynamic mid-download source joining" 在此处启用）。
- 流程：通知 → 源池插入新 `PullSource`（初始评分=池中位数）→ 调度器下一轮派片自然消费。**不重排进行中分片**——已派分片不迁移（迁移=浪费已传字节）；新源只参与后续派片。
- 通知丢失不致命：任务启动时已查询一次；WS 断线重连后（既有 `WebSocketRpcClient` 重连节奏）补一次查询对账。拍板依据：P2SP 设计 §11「WS 到达后不自动重试已启动任务」是 Stage 1 简化语义，本设计只对**进行中且有位图缺口**的任务放开注入，语义边界清晰。
- mirror 源无 WS 通知（R2 变更不广播，§16.2 既有约定）——mirror 池在任务启动时聚合，进行中不追加。拍板依据：mirror 集合静态是常态；动态价值集中在 swarm 新节点源。

## 4. 数据完整性

**拍板：V1 无分段哈希树，分片不做段级校验；整文件 sha256 终验强制。**

- 依据：分段树需要 announce 面改动（per-segment 哈希 = R1 结构变更 + swarmd 线协议版本化 + 全节点升级），与本设计「数据面增强、索引面不动」的边界冲突。而 P2SP 设计 §6.3 已定案「swarm 引入不新增信任平面」——坏源给错字节的命运=终验失败=任务失败，与坏 mirror 完全同命。分段树的增量价值（提前定位坏片）只在新坏源高频场景才兑现，V1 私有小圈不满足触发条件。
- 落点：全部分片完成后，走既有 `FileHasher::verify_streaming`（`libs/protocols/include/falcon/protocols/file_hash.hpp:114`）整文件校验；失败→任务失败+清除半成品（复用 metalink `verify_or_discard` 语义，P2SP 设计 §6.3）。**sha256 已知的任务才启用多源路径**（§1.1 启用条件），因此终验面永不缺哈希。
- 半成品不公告：复用 §6.1/§10.3 既有铁律——数据服务只注册完成文件，分片进行中的本地文件不可能被他人当源。此处重申为红线：SegmentedPuller 的落盘临时文件（`.falcon.<task>.part`）不进 `ISwarmDataRegistry`。

**分片位图持久化**（断点续传跨进程重启）：

```sql
-- daemon 既有任务库（TaskStorage 同库）新表
CREATE TABLE pull_segments (
  task_id   TEXT NOT NULL,          -- daemon 任务 id
  offset    INTEGER NOT NULL,       -- 分片起始字节
  length    INTEGER NOT NULL,       -- 分片长度（尾片<8MiB）
  state     INTEGER NOT NULL,       -- 0 待取 / 2 完成（进行中不落库，恢复时按待取处理）
  source    TEXT,                   -- 最后成功写入的源 origin（诊断用，非调度依据）
  PRIMARY KEY (task_id, offset)
);
```

- 写时机：分片完成即 upsert（一次写一行，频率≈文件大小/8MiB，可忽略）；任务终态（完成/失败/取消）时整表清该 task_id。
- 恢复语义：重启后按位图跳过已完成分片续拉；**size 或 ETag 变化检测不通过（If-Range 既有机制）→ 位图整表作废、临时文件重下**（对齐 http_handler.cpp:324-334 既有「续传被拒清临时文件」纪律——分片位图是同一资源语义的断点，不是新资源的起点）。
- 桌面进程内后端（`InProcessBackend`）同样落位（同一 SQLite 库路径），语义与 daemon 一致。

## 5. 与 by-sha256 服务对接

- **服务端零改动**。`apps/daemon/src/daemon/swarm_data_service.cpp` 已实现单区间 `Range: bytes=start-end|start-|-suffix` 解析（`parse_range`，:120-133）、`206 + Content-Range` 应答、`Accept-Ranges: bytes`、416/400/404/405 全错误路径（§17.1 十二用例覆盖）。SegmentedPuller 的分片请求就是普通单区间 Range GET，**每请求一连接**（服务端 `Connection: close` 既有约定，无 keep-alive）——每分片=每连接，与服务端模型天然对齐，无需连接复用改造。
- 客户端请求形状：`GET /by-sha256/<hex>` + `Range: bytes=<offset>-<end>`（闭区间，curl `CURLOPT_RANGE` 同形）+ `If-Range`（size+ETag 已知时附带——mirror 源沿用 R2 元数据；节点源不带 If-Range，数据服务无 ETag，靠位图恢复前的 size 对账）。206 应答校验 `Content-Range` 起始==请求起始，不符即按失败处理（对齐 http_handler.cpp:337-352「Range 被忽略即清临时文件」的既有严格纪律）。
- 服务端并发面：每连接独立线程（§17.1 detached-connection-thread ledger 既有形态），多分片并发=多连接并发，服务端无新状态；单文件多连接读压力在自托管小圈内可忽略（§7.4 内存主索引同规模论证）。

## 6. 任务语义集成

SegmentedPuller 全程挂 `IEventListener`（TaskManager 层既定集成点，P2SP 设计 §10.2 同层），任务面无新增概念：

| 语义 | 集成方式 |
|---|---|
| 限速 | 任务级限额均摊：`query_speed_limit(task_id)` / 活跃连接数，逐连接 `CURLOPT_MAX_RECV_SPEED_LARGE`（`download_segmented` 既有均摊形态，http_handler.cpp:415-425 同款）；全局限速由 TaskManager 层既有闸门继续生效 |
| 暂停/恢复 | 暂停=中止全部连接+位图落库；恢复=按位图续（位图恢复语义见 §4） |
| 取消 | 中止全部连接+清位图+清临时文件（既有取消语义原样） |
| 进度聚合 | 每分片 `downloaded` 原子计数 → 汇总 `update_progress`（SegmentDownloader 的 `Segment::downloaded` 同形态，`segment_downloader.hpp:22-27`），节流沿用 200ms 窗 |
| 失败 | §2 表：分片重试上限→任务级 NetworkException，形态与单源路径完全一致 |

**UI 进度行**：桌面下载列表行在既有速度/进度旁加只读字段「N 源 × M 分片」（如 `3 源 × 12 分片`；单源路径显示 `1 源`）。只读展示、不新增页面、不进任务详情——数据源=`task` 元数据扩展字段（`active_sources` / `active_segments` 两个计数），daemon RPC 与进程内后端同形透出。拍板依据：用户令范围是「分片加速」，UI 侧最小可观测即可；交互式源管理是独立立项的事。

## 7. 测试策略

**零回归铁律**：单源路径（`download_single` / `download_segmented`）与既有全部测试**一个字节不改**。多源路径是并列分支，`use_multi_source=false` 时控制流与现状逐指令同形。验收 = 既有 ctest 全绿 + 多源用例全绿；任何既有用例改动即设计违规。

| 组 | 用例 | 手段 |
|---|---|---|
| 单元 | 分片切分（8MiB/尾片/边界 size）；EWMA 评分与淘汰阈值；派片轮转与每源并发上限；位图持久化 round-trip；恢复时 size 不匹配作废位图 | gtest 纯逻辑，注入时钟 |
| loopback S3-1 | 双源择一：本地 HTTP 假 mirror + 真 daemon 数据服务（by-sha256）双源；慢源注入（限速）→ 择优命中快源；快源中途杀进程 → 切换次优源，任务成功 | 真二进制 + 回环随机端口（`swarm_rdv_loopback_test.cpp` 先例） |
| loopback S3-2 | 3 源并发拉 64MB 合成文件：全 206 分片到位、位图全 2、整文件 sha256 通过、吞吐 ≥ 单源最快基线；掐掉任一源（kill 数据服务）→ 任务不失败 | 同上 + 基线对照 |
| 注入 | 分片中途杀源（连接 RST）；源返回错字节（假数据服务）→ 整文件校验失败→任务失败（§6.3 零特权钉子）；Range 被拒（200 应答）→ 源降级单连接 | 假源服务可编程（参考 `metalink_handler_test` 假 mirror 形态） |
| 动态加入（S3-3） | 任务进行中 WS 通知新源 → 吞吐上升可观测（新源限速放开后聚合速率提升） | 真 swarmd + 通知时序控制 |
| 退化 | 无 sha256 任务、查询为空、查询失败 → 逐字节走既有路径（控制流断言）；Rendezvous 全程杀死 → 多源任务降级为单源完成 | 对照既有 e2e 铁律 (b)（P2SP 设计 §12 Stage 1） |

ASan：新增网络+线程代码全套零告警（仓内既定纪律，P2SP 设计 §12 Stage 2）。

## 8. 分期验收（对齐 todo）

| 期 | todo 行 | 验收口径（与 todo 行文逐条对应） |
|---|---|---|
| S3-1 | P2SP-S3-001 | 双源 loopback（一台节点 + 一台 mirror）：启动测速择优（慢源注入下命中快源）；快源失败切换次优；**现有全部测试零回归** |
| S3-2 | P2SP-S3-002 | 3 源 loopback 并发拉同一 ≥64MB 文件成功；掐掉任一源任务不失败；速率不低于单源最快；分片位图断点恢复 round-trip |
| S3-3 | P2SP-S3-003 | 注入式故障（分片中途杀源）成功率钉住、无停滞推进；动态加入源后吞吐上升可观测 |
| — | P2SP-S3-004/005 | 不在本设计（§0 边界），独立触发 |

每期独立可合并、独立可验收（P2SP 设计 §12 既有节奏）；S3-1 落地后 S3-2 的分片机制以 feature 独立分支演进，任何一期失败回滚不影响已合并期的单源保底。
