# Falcon 架构审查索引

- [2026-12-27 运行时一致性与模块边界复审](architecture-review-2026-12-27.md) 包含 ARCH-011 至 ARCH-027 的代码依据和验证场景。执行状态见[架构治理](../../todo.md#架构治理)。
- [第一轮 ARCH-001 至 ARCH-010](../../features.md#架构治理) 已归档。异步生命周期、SwarmDataService 线程回收、任务应用服务和启动编排等已有阶段性成果，后续复审按当前源码核对剩余风险。
- [整体架构与愿景](architecture.zh.md) 区分现有模块和拟议服务。

## 第一轮职责拆分评估（历史依据）

### ARCH-010：大型实现文件的职责边界评估

本项检查 `json_rpc_server_dispatch.cpp`、桌面主窗口实现和 Daemon 入口的真实函数分布、共享状态及构建组织。结论是先按下面的边界抽取可独立验证的职责；不应只把同一个长函数或相互依赖的成员函数搬进新 `.cpp`，也不应按行数拆成若干部分文件。

| 位置 | 当前职责 | 建议边界与顺序 | 拆分约束 |
| --- | --- | --- | --- |
| `apps/daemon/src/rpc/json_rpc_server_dispatch.cpp` | `dispatch_rpc()`（约 1,200 行）同时执行方法路由、RPC 参数/结果映射、任务与存储操作、回收站、设备配对/传输、存储浏览和 swarm 操作；MCP 也复用该入口。 | 先把仍留在分发器的任务命令/查询迁入应用服务，再将各协议族的参数校验及 JSON 映射提为独立 handler；由薄路由器统一 token 处理和 `DispatchOutcome`。优先依照 JSON-RPC 类型契约及已有 `DownloadTaskService`、`TaskQueryService` 逐组迁移。 | 现在将分支切到多个文件仍会让每个 handler 直接依赖同一组 engine/storage/service 成员，无法形成边界；必须先定义 handler 输入依赖和错误结果契约。验证原生方法、错误码、JSON 形状及 MCP 共用路径。 |
| `apps/desktop/src/main_window.cpp`、`main_window_runtime.cpp` | 已按初始化/页面构建与运行时回调分为两个编译单元；前者仍混有下载对话框、配对/设备传输、账号操作和导航，后者混有设置、托盘、IPC、下载任务操作及窗口事件。 | 沿用户流程继续抽取窄控制器/服务：设备配对与传输优先（网络/RPC、异步状态已有服务边界），再抽账号会话/资料流程；纯窗口布局、导航和 Qt 生命周期留在 `MainWindow`。运行时文件可按“设置与托盘”“任务与下载”组织，但应先由控制器降低对主窗口私有字段的直接访问。 | `MainWindow` 是 QWidget 且承载大量信号连接、页面指针和 GUI 线程回调；抽取类须明确 parent/RAII 所有权、GUI 线程约束、取消和析构语义。不能把 QWidget 操作迁入后台服务，也不重复拆分已存在的 `main_window_runtime.cpp` 运行时单元。 |
| `apps/daemon/src/main.cpp` | `main()` 混合 CLI/配置解析、daemonize、引擎和存储组装、恢复、swarm/RPC/MCP 启动、设备接口组装及配置热更新；ARCH-007 已把恢复与停机编排抽出。 | 先抽可纯测试的参数/配置解析；随后将运行时服务组装和热配置协调拆成独立启动协调器，保留 `main()` 做进程入口、日志/信号、配置与依赖注入。启动器按依赖顺序显式组装，不引入通用 service locator。 | 热更新 lambda 共享配置快照、announce 锁和多服务指针，必须保持启停顺序以及失败回滚/重载语义；依赖边界应先通过显式上下文/小接口稳定下来。恢复和关闭已有 `TaskRecoveryService`/`DaemonLifecycle`，不重复抽取。 |

后续实现建议分别作为可独立构建和回归的变更：RPC 按一组方法迁移一次；桌面每个控制器迁移时增加取消/销毁用例；Daemon 启动协调器需覆盖配置失败、部分启动失败与热更新。每组完成后检查对应 CMake 目标和相关测试，Qt 文件变更使用 Qt C++ review。此次 ARCH-010 只完成边界评估，不改生产代码；上述拆分是后续实现工作，不以“新建文件”本身视为完成。
