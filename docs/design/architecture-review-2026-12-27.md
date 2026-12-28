# Falcon 运行时一致性与模块边界复审

审查日期为 2026-12-27，代码基线为 `ca0e8d74`。本轮延续[上一轮架构审查](architecture-review.md)，本文保留该基线的审查结果，后续修复及验证请查 [已完成记录](../../features.md#架构治理) 与 [尚未完成的事项](../../todo.md#架构治理)。沿用已有编号，上一轮讨论清单中的第 1 至 17 项依次对应 ARCH-011 至 ARCH-027。

本次为静态审查。下列调用路径、默认值和返回值处理可从源码核对。并发时序、故障后果与性能影响属于待验证风险，未执行压力测试或故障注入。各项验收描述的是预期结果。优先级沿用项目约定，P0 为发布阻塞。

## 结论与现有边界

最先要解决的是任务状态由谁提交、何时算提交完成。当前一次操作可能由应用服务、RPC 分发器和监听器分别更新 SQLite。只要旧事件晚到、停机过早或文件变更后写库失败，重启时看到的记录就可能和用户最后一次操作不一致。

```text
Desktop 本地后端 → DownloadEngine
Desktop 远程后端 / MCP → RPC 分发器
                         ├→ DownloadTaskService → 引擎及 SQLite
                         └→ 批量控制、文件及历史操作 → 引擎、磁盘及 SQLite

DownloadEngine → TaskManager → Scheduler / TransferSession
                         └→ EventDispatcher ┬→ TaskStorageListener → SQLite
                                            └→ 事件桥 → WebSocket / SSE
```

已有 ARCH-003 的创建补偿、ARCH-004 的任务服务、ARCH-007 的恢复与停机编排均可复用。本轮检查它们之间的交接，以及尚未迁入服务的业务。ARCH-002 已治理 SwarmDataService 的连接，本轮 ARCH-015 针对独立的 JsonRpcServer。原任务的验收记录保持不变。

## 建议实施顺序

1. **先固定可复现的边界条件。** 用可控会话和延迟写库测试覆盖恢复、停机与迟到事件。优先修复首次监听时序，RPC 连接治理可独立推进。
2. **确定提交语义。** 以任务 ID、执行代次和状态版本判断更新顺序。区分命令已受理、运行状态已改变和检查点已提交。允许合并进度，关键状态须有可靠提交路径，停机等待该路径完成。
3. **统一业务入口。** 本地适配器和远程 RPC 调用共享应用服务。文件与数据库跨资源操作要能补偿，补偿失败时保留重启可用的恢复信息。先明确排队意图，再统一双后端创建行为。
4. **分开处理列表和变更。** 列表使用稳定分页，变更流使用可检测缺口的游标。单个任务的版本不能单独充当全局游标。实现增量协议前，先保证不完整查询不会覆盖完整快照。
5. **最后按职责调整模块。** 保留 Scheduler、TransferSession、资源预算和 OutputCommitter。通过契约测试后再决定哪些服务下沉到共享库，避免只移动文件。

## P0 发布阻塞

### ARCH-011 任务状态写入与版本控制

单任务控制、批量控制和异步监听器都能写状态。SQLite 更新只按任务 ID 匹配。互斥锁能串行执行 SQL，但不能判断哪次状态转换更新。迟到的旧事件可能覆盖新状态。

**建议与验收**　统一状态提交入口，区分执行代次和代次内的状态版本。快速暂停、恢复、取消后注入旧事件及重复事件，验证内存、SQLite 与重启结果一致。

**代码依据**　[download_task_service.cpp:118](../../apps/daemon/src/application/download_task_service.cpp#L118)、[task_storage_listener.cpp:30](../../apps/daemon/src/storage/task_storage_listener.cpp#L30)、[json_rpc_server_dispatch.cpp:165](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L165)、[task_storage.cpp:625](../../apps/daemon/src/storage/task_storage.cpp#L625)

### ARCH-012 状态事件可靠性与顺序

默认两个消费者从容量 10000 的队列取事件，出队后再竞争监听器锁。满队列拒绝入队，状态分发封装没有处理失败。慢回调还会拖延其他监听器。终态丢失或乱序需要受控调度复现。

**建议与验收**　按任务有序提交关键状态，合并普通进度并隔离外部通知。阻塞消费者、填满队列并交错投递错误和终态，验证终态及错误可恢复，写入失败可观测。

**代码依据**　[event_dispatcher.hpp:147](../../libs/core/include/falcon/event_dispatcher.hpp#L147)、[event_dispatcher.cpp:85](../../libs/core/src/event_dispatcher.cpp#L85)、[event_dispatcher.cpp:162](../../libs/core/src/event_dispatcher.cpp#L162)、[task_manager_impl.hpp:699](../../libs/core/src/task_manager_impl.hpp#L699)

### ARCH-013 恢复前注册监听器和依赖

恢复服务可能立即启动任务，此时持久化监听器和可选的多源提供方尚未装配。若快速任务的事件已分发，后来注册的监听器收不到这些事件。

**建议与验收**　分离任务重建与恢复调度，先装配监听器和已启用的依赖。用立即成功、立即失败的会话验证首次终态落库，重启后不重复执行。

**代码依据**　[main.cpp:434](../../apps/daemon/src/main.cpp#L434)、[main.cpp:455](../../apps/daemon/src/main.cpp#L455)、[main.cpp:524](../../apps/daemon/src/main.cpp#L524)、[task_recovery_service.cpp:74](../../apps/daemon/src/daemon/task_recovery_service.cpp#L74)

### ARCH-014 停机等待事件与持久化完成

引擎先更新活动集合，再分发状态事件。停机最多轮询活动数约 5 秒，随后监听器停止并清缓存。活动数归零时，最后的进度和暂停事件仍可能在队列中。

**建议与验收**　停止接收新工作后等待执行、关键事件和持久化完成。人为延迟写库再停机，验证重启后的状态和字节数，超时须报告未完成项及恢复方式。

**代码依据**　[main.cpp:606](../../apps/daemon/src/main.cpp#L606)、[daemon_lifecycle.cpp:9](../../apps/daemon/src/daemon/daemon_lifecycle.cpp#L9)、[task_storage_listener.cpp:100](../../apps/daemon/src/storage/task_storage_listener.cpp#L100)、[task_manager_impl.hpp:696](../../libs/core/src/task_manager_impl.hpp#L696)

### ARCH-015 RPC 连接回收与慢客户端隔离

每个连接创建线程，直到 stop 才集中回收。普通 HTTP 请求阻塞读取，停机唤醒列表只覆盖已登记的 WS 和 SSE。广播同步发送，停机又先摘除监听器，慢连接可能拖延事件处理和停机。

**建议与验收**　限制并发、及时回收线程、跟踪全部连接并设置读写期限。反复短连、请求未读完和订阅端停止读取时，验证资源有界、落库正常、停机在配置期限内完成。

**代码依据**　[json_rpc_server.cpp:517](../../apps/daemon/src/rpc/json_rpc_server.cpp#L517)、[json_rpc_server.cpp:576](../../apps/daemon/src/rpc/json_rpc_server.cpp#L576)、[json_rpc_server.cpp:591](../../apps/daemon/src/rpc/json_rpc_server.cpp#L591)、[json_rpc_server.cpp:928](../../apps/daemon/src/rpc/json_rpc_server.cpp#L928)

## P1 业务一致性与查询

### ARCH-016 文件变更与任务记录一致性

重命名和移动成功后忽略 update_task 的返回值。数据库若仍保存旧路径，重启校验可能把实际存在的成品判为失败。

**建议与验收**　为改名和移动增加可恢复的操作记录或补偿。注入数据库写入、补偿失败及中途退出，验证不会误报成功，重启可定位成品并保留恢复线索。

**代码依据**　[json_rpc_server_dispatch.cpp:364](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L364)、[json_rpc_server_dispatch.cpp:464](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L464)、[task_recovery_service.cpp:41](../../apps/daemon/src/daemon/task_recovery_service.cpp#L41)

### ARCH-017 应用服务覆盖剩余 RPC 用例

创建与单任务查询已有服务，批量控制、文件、回收站、历史仍由分发器直接协调引擎和存储。各入口容易形成不同的错误和回滚语义。

**建议与验收**　按用例迁移批量控制、文件、回收站和历史操作，保留协议映射。对照迁移前后 JSON-RPC 响应、错误码和已有 MCP 工具行为，覆盖失败补偿。

**代码依据**　[json_rpc_server_dispatch.cpp:165](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L165)、[json_rpc_server_dispatch.cpp:385](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L385)、[json_rpc_server_dispatch.cpp:494](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L494)、[download_task_service.cpp:126](../../apps/daemon/src/application/download_task_service.cpp#L126)

### ARCH-018 区分排队意图与运行状态

提交入队和仅创建均可保持 Pending。恢复只自动启动 Preparing 和 Downloading，缺少持久化信息来区分等待并发槽位和用户暂不启动。

**建议与验收**　保存用户期望与调度意图并定义旧记录兼容规则。并发槽位占满时异常退出，重启后排队任务继续，暂不启动和用户暂停的任务保持静止。

**代码依据**　[task_manager_impl.hpp:222](../../libs/core/src/task_manager_impl.hpp#L222)、[download_task_service.cpp:18](../../apps/daemon/src/application/download_task_service.cpp#L18)、[task_recovery_service.cpp:72](../../apps/daemon/src/daemon/task_recovery_service.cpp#L72)

### ARCH-019 桌面本地与远程后端行为一致

发现页传入 false 时，本地后端按参数决定是否启动，远程后端明确忽略 start_immediately。回收站也由桌面服务按后端分别编排。

**建议与验收**　让远程创建遵守暂不启动选项，统一文件和回收站失败语义。两种后端运行同一组创建、启动、删除、恢复及失败测试，验证副作用和返回值一致。

**代码依据**　[discovery_page.cpp:1129](../../apps/desktop/src/pages/discovery_page.cpp#L1129)、[download_backend.cpp:125](../../apps/desktop/src/services/download_backend.cpp#L125)、[download_backend.cpp:375](../../apps/desktop/src/services/download_backend.cpp#L375)、[download_service.cpp:242](../../apps/desktop/src/services/download_service.cpp#L242)

### ARCH-020 桌面任务增量同步与失败处理

默认 500 ms 轮询，分三次读取任务后另取统计，等待和停止列表各取前 10000 条。某次失败仍可返回部分列表。跨请求的状态迁移可能造成重复、缺失或通知遗漏。

**建议与验收**　先保留最后一次完整快照，再支持按版本补齐变更、删除和断线缺口。验证部分请求失败、跨页迁移、重复通知和断线重连后列表与服务端一致。

**代码依据**　[download_service.hpp:60](../../apps/desktop/src/services/download_service.hpp#L60)、[download_backend.cpp:538](../../apps/desktop/src/services/download_backend.cpp#L538)、[websocket_rpc_client.cpp:667](../../libs/common/src/websocket_rpc_client.cpp#L667)、[download_service.cpp:461](../../apps/desktop/src/services/download_service.cpp#L461)

### ARCH-021 历史任务查询下推与统计

历史列表按状态读取记录，在内存中与引擎去重并构造 JSON 后才分页。统计也会取出记录。大查询与进度更新共享存储锁，实际延迟待测。

**建议与验收**　将过滤、稳定排序、分页和聚合下推，保留内存与历史去重规则。用十万条记录验证翻页无重漏，记录扫描量、序列化条数、查询及并发写入延迟。

**代码依据**　[json_rpc_server_dispatch.cpp:1262](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L1262)、[json_rpc_server_detail.hpp:277](../../apps/daemon/src/rpc/json_rpc_server_detail.hpp#L277)、[task_storage.cpp:434](../../apps/daemon/src/storage/task_storage.cpp#L434)、[json_rpc_server_dispatch.cpp:856](../../apps/daemon/src/rpc/json_rpc_server_dispatch.cpp#L856)

### ARCH-022 任务配置与凭据分离

代理密码和自定义请求头随 options_json 保存。请求头可能含授权值，普通任务记录会因此携带敏感数据。实际内容取决于用户配置。

**建议与验收**　凭据改用受控存储引用，定义旧库迁移及引用失效行为。用虚构敏感值验证新建与迁移后的任务记录不含原值，凭据缺失时给出可处理的错误。

**代码依据**　[task_storage.cpp:953](../../apps/daemon/src/storage/task_storage.cpp#L953)、[task_storage.cpp:286](../../apps/daemon/src/storage/task_storage.cpp#L286)

## P2 模块治理与扩展

### ARCH-023 拆分 TaskManager 内部职责

任务注册、调度、状态恢复、会话创建、预算注入和事件处理集中在同一实现，涉及多个锁和执行代次。拆分时容易改变取消和迟到回调语义。

**建议与验收**　保留公开 API，逐步分离注册、调度、会话执行与事件处理。每步回归并发上限、优先级、暂停取消、旧代回调及资源释放。

**代码依据**　[task_manager_impl.hpp:80](../../libs/core/src/task_manager_impl.hpp#L80)、[task_manager_impl.hpp:654](../../libs/core/src/task_manager_impl.hpp#L654)、[task_manager_impl.hpp:884](../../libs/core/src/task_manager_impl.hpp#L884)

### ARCH-024 统一任务检查点与恢复规则

Core 状态文件和 Daemon SQLite 各自映射任务字段并解释恢复状态。新增选项时可能产生不同默认值，部署方式也可能有合理差异。

**建议与验收**　定义共享检查点字段、版本和恢复规则，列出各介质特有字段。对文件和 SQLite 跑同一组旧版本读取、新版本往返及损坏记录隔离测试。

**代码依据**　[task_manager_persist_helpers.hpp](../../libs/core/src/task_manager_persist_helpers.hpp)、[task_manager_impl.hpp:646](../../libs/core/src/task_manager_impl.hpp#L646)、[task_storage.cpp:953](../../apps/daemon/src/storage/task_storage.cpp#L953)、[task_recovery_service.cpp:22](../../apps/daemon/src/daemon/task_recovery_service.cpp#L22)

### ARCH-025 搜索提供方与本地查询优化

本地搜索先加载全部任务，再匹配 URL、文件名和路径，limit 只限制匹配结果。大历史库可能拖延下载状态写入。

**建议与验收**　将关键词过滤和结果上限下推，按实测决定是否引入全文索引。覆盖多范围超时、取消、部分失败及无 SQLite 构建，比较并发下载时的写入延迟。

**代码依据**　[search_service.cpp:98](../../apps/daemon/src/rpc/search_service.cpp#L98)、[task_storage.cpp:434](../../apps/daemon/src/storage/task_storage.cpp#L434)、[task_storage.hpp:82](../../apps/daemon/src/storage/task_storage.hpp#L82)

### ARCH-026 跨应用客户端依赖治理

根构建脚本在添加应用目录后补链账号和 swarm 客户端，复用能力的可用性依赖目录处理顺序及可选目标。

**建议与验收**　把复用客户端声明成独立目标，消费端显式声明依赖。分别验证 CLI、Daemon 独立构建及账号、swarm 开关组合，检查关闭时无隐式链接。

**代码依据**　[CMakeLists.txt:451](../../CMakeLists.txt#L451)、[CMakeLists.txt:459](../../CMakeLists.txt#L459)、[CMakeLists.txt:467](../../CMakeLists.txt#L467)、[CMakeLists.txt:162](../../apps/daemon/CMakeLists.txt#L162)

### ARCH-027 更新架构说明与依赖检查

架构总览仍有 packages 路径，模块图未覆盖 scheduler、connects、download、task_files 等目标。当前行为和拟议设计容易混淆。

**建议与验收**　按实际 CMake 目标更新模块图、状态所有权、事件顺序、启停和双后端契约。增加依赖方向检查，用允许与禁止的示例验证检查有效。

**代码依据**　[index.md:14](../../docs/src/architecture/index.md#L14)、[modules.md](../../docs/src/architecture/modules.md)、[CMakeLists.txt:298](../../CMakeLists.txt#L298)
