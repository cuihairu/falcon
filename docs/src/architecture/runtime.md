# 运行时入口

Falcon 通过 CLI、daemon 和桌面应用提供不同交互入口。需要本机下载时，这些入口可以使用相同的 C++ 下载引擎工厂；远程桌面模式由 daemon 所在主机执行任务，桌面端经 RPC 访问远端状态。具体服务是否启动取决于构建和运行配置。

## CLI

`falcon-cli` 解析命令行参数与配置，构造下载任务并调用引擎。终端进度和信号处理属于 CLI；协议实现不直接负责终端输出。

## Daemon

`falcon-daemon` 持有下载引擎，并可提供任务持久化、HTTP JSON-RPC、WebSocket 事件和 MCP 等入口。RPC 负责认证、请求校验、方法分发及结果映射；文件传输仍由 daemon 主机上的下载引擎与协议实现执行。存储或扩展服务并非所有部署都必须开启。

## Desktop

`apps/desktop` 使用 Qt 展示任务和配置，并通过 backend 访问任务。local backend 在桌面进程内访问本地引擎；remote backend 访问远程 daemon，任务执行和输出文件由远端主机管理。界面层负责把后台通知安全地切回 Qt UI 线程。

## Browser Extension

`apps/browser_extension` 捕获或提交浏览器中的下载请求，按配置通过桌面 IPC 的 `/v1/add` 或直接通过 Daemon JSON-RPC 的 `falcon.task.create` 提交。扩展本身不链接 C++ 下载库，也不负责传输调度。

```text
Browser Extension → Desktop IPC → Desktop → 所选下载后端
Browser Extension → Daemon JSON-RPC → Daemon engine
```

## 任务生命周期

1. 宿主通过 `DownloadEngine::add_task()` 创建任务；调用 `start_task(id)` 后才提交执行。
2. core 根据 URL 从已注册协议中选择实现，并由协议创建本次执行所用的 `TransferSession`。
3. Scheduler 管理执行工作；会话通过受约束的输出、预算、取消和事件接口与 core 协作。
4. RPC、UI 和 CLI 将核心状态映射为各自的表示。daemon 持久化和恢复由服务层编排，不由协议 handler 负责。

原生会话创建失败会作为任务执行失败处理。旧 handler API 仍在公共接口中供兼容使用，但 TaskManager 不会静默回退到旧下载入口。

## 状态所有权、事件顺序与启停

### 状态所有权

| 状态 | 所有者 | 边界与持久化 |
|---|---|---|
| `DownloadTask` / `TaskStatus` / 进度 | core `TaskManager::Impl` | 任务对象由引擎持有；文件状态快照由 `save_state/load_state` 全量读写（v5 携带共享检查点 v1） |
| 活动任务集合与事件分发 | `detail::TaskManagerEventBridge` | 维护 `active_tasks_` 并转发 `EventDispatcher`；生命周期由 `detail::TaskListenerRegistry` 管理，析构时逐一解绑防止迟到回调 |
| 持久化任务记录与检查点版本 | daemon `TaskStorage` | SQLite `schema_meta` v5；`(generation, revision)` 单调比较，凭据只存受控引用（ARCH-022/024） |
| 启动意图与恢复 | daemon `TaskRecoveryService` | 读取 SQLite 记录，先解决未决文件改名/移动，再按 `run_requested` 与状态决定重启或暂停；终态任务不重启 |
| 桌面任务列表缓存 | desktop `TaskSnapshotCache` | 保留最后一次完整快照，按 `falcon.task.sync` 版本补齐变更/删除/断线缺口（ARCH-020） |

### 事件顺序

1. 协议会话产生 `ProgressInfo` / 状态变更，经 `TaskListenerRegistry` 绑定的回调进入 `TaskManagerEventBridge`。
2. 事件桥先更新活动集合，再经 `EventDispatcher` 同步分发给监听器；`Completed` 事件在 `get_task()` 成功取得输出路径、总长度和耗时后派发一次，重复 `Completed→Completed` 不重复触发。
3. daemon 侧 `TaskCheckpointWriter` 与 UI 通知队列分离：检查点按变更顺序串行提交 SQLite，进度按 1 秒节流并可合并；状态变更作为屏障不被进度合并吞掉。
4. 检查点应用采用共享 `(generation, revision)` 字典序，旧于或等于当前版本的观测被忽略；桌面同步按版本补齐，重复通知幂等。
5. 监听器回调可能来自工作线程；桌面 UI 必须在 Qt 线程消费快照，慢 UI 不阻塞关键状态提交。

### 启停顺序

- **Daemon 启动**：加载配置 → 打开 `TaskStorage` 并迁移 schema → 启动下载引擎 → `TaskRecoveryService::restore()` 解决未决文件意图并恢复可续传任务 → `schedule()` 仅启动明确具备启动意图的任务 → 启动 RPC / WebSocket / MCP。
- **Daemon 停止**：停止接收新请求 → 停止引擎与恢复调度 → 排空 `TaskCheckpointWriter` 队列 → 关闭存储与凭据库。
- **桌面本地后端**：创建进程内引擎并绑定 `TaskSnapshotCache`，退出时解绑所有任务监听器并释放输出路径预留。
- **桌面远程后端**：连接 daemon RPC，依赖 WebSocket 事件触发刷新，不直接读写远端任务存储；连接断开时保留最后完整快照，重连后按版本补齐缺口。

## 双后端契约

桌面 local/remote 后端由统一行为契约约束（详见[桌面下载后端](./desktop-backend-decoupling.md)）：创建但暂不启动、文件操作与回收站、失败补偿、断线重连和部分列表请求失败在两端行为一致。公共 `falcon_task_files` 服务承载文件与回收站语义，远程端在发起文件操作前确认 daemon 能力；local 后端在 daemon 未启动时可延迟启动，远程端不隐式启动本地引擎。

## 入口选择

| 用途 | 入口 |
|---|---|
| 脚本或交互式命令行下载 | CLI |
| 后台任务、远程控制或服务集成 | Daemon RPC |
| 桌面交互与浏览器请求接管 | Desktop + Browser Extension |
| C++ 产品复用下载能力 | `Falcon::download`，或按需组合 core/protocols |

Falcon 当前公开下载库是 C++ API。移动端语言绑定、iOS/Android/HarmonyOS 系统后台传输适配、SDK 功能策略层和播放器随机读取数据源属于规划；现有库边界有助于后续适配，但不等于这些平台已支持。
