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

## 入口选择

| 用途 | 入口 |
|---|---|
| 脚本或交互式命令行下载 | CLI |
| 后台任务、远程控制或服务集成 | Daemon RPC |
| 桌面交互与浏览器请求接管 | Desktop + Browser Extension |
| C++ 产品复用下载能力 | `Falcon::download`，或按需组合 core/protocols |

Falcon 当前公开下载库是 C++ API。移动端语言绑定、iOS/Android/HarmonyOS 系统后台传输适配、SDK 功能策略层和播放器随机读取数据源属于规划；现有库边界有助于后续适配，但不等于这些平台已支持。
