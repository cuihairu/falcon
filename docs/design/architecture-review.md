# Falcon 架构审查

> 基于仓库代码阅读整理，记录可观察到的职责边界和风险点，作为重构待办的背景。每项风险的复现与修复状态以根目录 `todo.md` 为准。

## 当前结构

仓库按应用和共享库划分。`apps/` 包含桌面端、daemon、CLI、账号服务、swarm 服务和浏览器扩展；`libs/` 包含 common、core、protocols、storage、drives、task_files。顶层模块划分清楚，已有协议扩展和测试基础。

主要问题集中在应用内部：RPC 分发器同时解析协议、编排任务和操作存储；桌面主窗口承担多种流程；部分异步操作使用嵌套事件循环或同步等待；任务状态跨内存引擎、SQLite 和回收站变更时缺少明确的一致性边界。

## 重点问题

### P0：异步任务捕获局部变量引用

`apps/desktop/src/services/storage_service.cpp` 的连接与探活任务曾通过引用捕获局部 `error_message`，等待超时后后台任务可能继续写入已销毁对象。ARCH-001 已修复：`detail::run_connection_attempt` 让 worker 按值返回成功状态和错误信息；超时后调用方丢弃结果，后台任务凭自持参数与浏览器引用安全完成。`StorageConnectionRunnerTest.LateWorkerCompletionIsSafeAndDiscarded` 覆盖超时后 worker 完成，VS2026 下 StorageConnectionRunner + StorageService 测试 25/25 通过。详见 `todo.md` 的 ARCH-001。

### P0：SwarmDataService 使用分离线程

`apps/daemon/src/daemon/swarm_data_service.cpp` 曾为每个连接创建 `detach()` 线程，并在停止时最多等待五秒，可能留下访问已销毁服务对象的线程。ARCH-002 已改为固定 4 个 worker 和最多 32 个等待连接；超额连接关闭。停机先停止并 join accept，再 shutdown 所有已接收 socket 并 join 全部 worker；读写超时确保空闲或阻塞 socket 能收口。回归覆盖并发客户端与活动连接期间停机：WSL 全套 16/16、VS2026 Windows 停机测试 1/1 通过。详见 `todo.md` 的 ARCH-002。

### P1：任务操作跨引擎和持久化缺少明确失败语义

`apps/daemon/src/rpc/json_rpc_server_dispatch.cpp` 的任务创建路径先创建引擎任务，再尝试持久化，随后启动任务；存储和启动结果曾没有完整反馈。ARCH-003 已为这些 RPC 路径定义失败语义：持久化创建失败会丢弃尚未入队的引擎任务；启动失败会取消并移除任务，同时删除记录，删除失败时将记录标记为终态以阻止启动恢复重启。暂停、恢复和取消会检查状态落库结果，并在 RPC 错误中说明内存状态已变化、重启可能恢复旧状态。删除及清理先处理并检查持久化，再修改引擎；可补偿时尝试恢复记录。回收站先写清单并暂存成品，后删除引擎和存储记录，失败时尝试恢复回收站条目。`TrashStore::add` 现在报告清单写入失败，并回滚内存条目及文件移动；Windows 清单采用可替换现有文件的原子替换。文件永久删除等不可逆步骤会在错误信息中说明已发生的部分变更。补偿仍失败时，RPC 明确告知记录或回收站条目仍可恢复。除 `aria2.addUri` 外的其余操作仍留在 RPC 分发器，后续逐步迁入应用服务；WSL core 449/449、RPC 存储集成 28/28 通过，VS2026 RPC 目标链接成功，core 测试链接被 GoogleTest 版本符号不匹配阻断。详见 `todo.md` 的 ARCH-003。

### P1：RPC 分发器混合协议与业务职责

`json_rpc_server_dispatch.cpp` 同时处理参数解析、任务生命周期、存储、文件判断及回收站流程。ARCH-004 已新增协议无关的 `DownloadTaskService` 与 `TaskQueryService`：`aria2.addUri` 的创建/启动/持久化补偿和 `aria2.tellStatus` 的内存优先、历史回落查询由服务负责，dispatcher 保留参数解析、JSON 转换和错误码映射。MCP 工具仍经共享 dispatcher 调用，因此创建与查询走同一服务逻辑，aria2 GID 和状态 JSON 保持兼容。其余任务控制、列表、回收站与恢复流程待后续逐步迁移到应用服务；`json_rpc_server_dispatch.cpp` 的职责尚未完全收敛。验证：WSL 存储集成 28/28、MCP/RPC 145/145（另有两个需 SFTP/SMB 插件的既有分类用例在该环境失败）；VS2026 RPC 测试目标全量重建链接通过。详见 `todo.md` 的 ARCH-004。

### P1：桌面窗口职责集中，异步方式不统一

`main_window.cpp` 与 `main_window_runtime.cpp` 实现体量较大。ARCH-005 已把默认下载选项/重下载策略提取到 `DownloadRequestService`，把设备发现、在线探测、传输提交/取消及进度响应映射提取到 `DeviceTransferService`，并将设备数据投影移到独立类型头。ARCH-006 又将真实配对、设备发现和 NAS 节点下发的 worker 等待改为 watcher 回调与超时定时器，移除这些路径的嵌套 `QEventLoop`。`SearchService` worker 不再捕获服务对象，watcher 承载结果交付；取消/替换搜索时丢弃旧结果，服务析构不会等待 worker。由于协议层代理设置是进程全局值，搜索期间的临时覆盖已串行化。剩余 `processEvents()` 仅用于截屏前刷新隐藏窗口；普通模态对话框仍使用 Qt 的 `exec()`。VS2026 桌面/发现页目标构建通过，发现页测试 12/12 通过，Qt C++ review lint 未发现问题。详见 `todo.md` 的 ARCH-005/006。

### P1：Daemon 入口包含恢复业务

ARCH-007 已将任务恢复抽到 `TaskRecoveryService`，入口只组装存储与引擎；无效或不支持的持久化 URL 单独记为恢复失败，不阻断其他记录。`DaemonLifecycle` 将停机顺序固定为清理 swarm provider 与分片存储接缝、停止 RPC 和 swarm 数据服务、排空下载引擎、停止持久化监听器，并用 `call_once` 保证并发/重复停机只执行一遍。启动依赖仍由 `main.cpp` 构造顺序和 CMake target 链表达，未再另造通用容器。WSL 与 VS2026 daemon 应用测试均 2/2 通过，daemon 目标构建通过。详见 `todo.md` 的 ARCH-007。

### P2：构建和目录约定

ARCH-008 已将桌面同步/传输、界面工具、归档和共用领域实现收敛为四个内部 CMake 库，由生产应用与对应测试共同链接；16 个源文件不再被多个目标重复编译，测试 CMake 直接引用生产 `.cpp` 的位置由 91 处降到 40 处。其余重复编译留待按依赖边界继续抽取，避免把页面或应用级对象强行塞进一个大库。VS2026 下桌面程序和涉及目标构建通过，传输/同步和纯数据工具回归通过；搜索插件未能加载的测试用例与无桌面会话下 Qt GUI 测试发现挂起属于当前验证环境限制。详见 `todo.md` 的 ARCH-008。

ARCH-009 已在中英文架构文档中记录三种扩展模型：协议 handler 和资源浏览器由应用显式注册/工厂注册并随 C++ 库同版本构建；网盘/服务 provider 通过 `PluginLoader` 加载并校验稳定 C11 ABI 主版本，宿主服务注入必须早于首次访问，reload 前须销毁 loader 创建的实例并释放借用指针。目录无需统一：前两者是仓内源码扩展，`plugins/drives/` 是独立分发的运行时 ABI 模块，依赖与生命周期边界不同。协议注册、存储工厂和 loader/ABI 声明均已与源码核对；不涉及代码改动。详见 `todo.md` 的 ARCH-009。

若干文件体积较大，例如桌面主窗口、下载页面、RPC 分发器、Daemon 入口和分段拉取器。体积是进一步检查职责的信号，不应仅按行数机械拆分。ARCH-010 将先沿业务/协议职责评估边界和已有服务抽取，再决定是否拆分及如何验证。

### ARCH-010：大型实现文件的职责边界评估

本项检查 `json_rpc_server_dispatch.cpp`、桌面主窗口实现和 Daemon 入口的真实函数分布、共享状态及构建组织。结论是先按下面的边界抽取可独立验证的职责；不应只把同一个长函数或相互依赖的成员函数搬进新 `.cpp`，也不应按行数拆成若干部分文件。

| 位置 | 当前职责 | 建议边界与顺序 | 拆分约束 |
| --- | --- | --- | --- |
| `apps/daemon/src/rpc/json_rpc_server_dispatch.cpp` | `dispatch_rpc()`（约 1,200 行）同时执行方法路由、aria2 兼容参数/结果映射、任务与存储操作、回收站、设备配对/传输、存储浏览和 swarm 操作；MCP 也复用该入口。 | 先把仍留在分发器的任务命令/查询迁入应用服务，再将各协议族的参数校验及 JSON 映射提为独立 handler；由薄路由器统一 token 处理和 `DispatchOutcome`。优先依照 JSON-RPC 类型契约及已有 `DownloadTaskService`、`TaskQueryService` 逐组迁移。 | 现在将分支切到多个文件仍会让每个 handler 直接依赖同一组 engine/storage/service 成员，无法形成边界；必须先定义 handler 输入依赖和错误结果契约。保留 aria2 method 名、错误码、JSON 形状及 MCP 共用路径作为回归条件。 |
| `apps/desktop/src/main_window.cpp`、`main_window_runtime.cpp` | 已按初始化/页面构建与运行时回调分为两个编译单元；前者仍混有下载对话框、配对/设备传输、账号操作和导航，后者混有设置、托盘、IPC、下载任务操作及窗口事件。 | 沿用户流程继续抽取窄控制器/服务：设备配对与传输优先（网络/RPC、异步状态已有服务边界），再抽账号会话/资料流程；纯窗口布局、导航和 Qt 生命周期留在 `MainWindow`。运行时文件可按“设置与托盘”“任务与下载”组织，但应先由控制器降低对主窗口私有字段的直接访问。 | `MainWindow` 是 QWidget 且承载大量信号连接、页面指针和 GUI 线程回调；抽取类须明确 parent/RAII 所有权、GUI 线程约束、取消和析构语义。不能把 QWidget 操作迁入后台服务，也不重复拆分已存在的 `main_window_runtime.cpp` 运行时单元。 |
| `apps/daemon/src/main.cpp` | `main()` 混合 CLI/配置解析、daemonize、引擎和存储组装、恢复、swarm/RPC/MCP 启动、设备接口组装及配置热更新；ARCH-007 已把恢复与停机编排抽出。 | 先抽可纯测试的参数/配置解析；随后将运行时服务组装和热配置协调拆成独立启动协调器，保留 `main()` 做进程入口、日志/信号、配置与依赖注入。启动器按依赖顺序显式组装，不引入通用 service locator。 | 热更新 lambda 共享配置快照、announce 锁和多服务指针，必须保持启停顺序以及失败回滚/重载语义；依赖边界应先通过显式上下文/小接口稳定下来。恢复和关闭已有 `TaskRecoveryService`/`DaemonLifecycle`，不重复抽取。 |

后续实现建议分别作为可独立构建和回归的变更：RPC 按一组方法迁移一次；桌面每个控制器迁移时增加取消/销毁用例；Daemon 启动协调器需覆盖配置失败、部分启动失败与热更新。每组完成后检查对应 CMake 目标和相关测试，Qt 文件变更使用 Qt C++ review。此次 ARCH-010 只完成边界评估，不改生产代码；上述拆分是后续实现工作，不以“新建文件”本身视为完成。

## 建议目标边界

优先明确 [JSON-RPC 类型契约](rpc-contracts.md)。先用 `aria2.addUri` 和 `aria2.tellStatus` 串起请求、结果、错误及领域类型转换，再按相同规则迁移其他方法。对应根目录 `todo.md` 中的 RPC-TYPE-001 至 005。

```text
Desktop / CLI / JSON-RPC / MCP
                 ↓
          Application Services
          ├── Task Commands
          ├── Task Queries
          ├── Recovery
          └── Trash
                 ↓
       DownloadEngine + Repository
          ├── Protocols
          ├── SQLite
          └── Task Files
```

`core` 维护下载执行和运行时状态，不依赖 Qt、RPC 或 SQLite。应用服务编排用例和状态一致性。接入层负责用户交互或协议适配。存储实现通过仓储接口提供给应用服务。

## 重构顺序

1. 修复异步引用和线程退出生命周期风险，补充针对超时与停机的回归验证。
2. 为任务创建、启动、删除和回收站操作定义一致的失败语义。
3. 提取任务应用服务，再让 JSON-RPC、MCP 和桌面流程复用。
4. 拆分桌面控制器与 Daemon 生命周期管理，统一异步处理方式。
5. 收敛测试目标和插件约定，按职责拆分大文件。

本审查是静态分析，风险项需要结合现有停止顺序、线程安全约束及测试验证后再定级；本文件不代表已复现的运行缺陷。
