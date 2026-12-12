# 运行时入口

Falcon 的核心能力通过多个入口暴露。不同入口共享 `DownloadEngine`、协议处理器和事件系统，但各自负责不同的交互方式。

## CLI

`falcon-cli` 面向命令行下载场景。

主要职责：

- 解析命令行参数和配置文件。
- 创建 `DownloadEngine` 和 `DownloadOptions`。
- 通过 `IEventListener` 渲染单任务或多任务进度。
- 处理 `SIGINT`/`SIGTERM`，中断时调用 `cancel_all()`。
- 支持批量 URL、代理、输出目录、并发数等常用选项。

CLI 不直接实现协议下载逻辑，而是把 URL 和选项交给核心引擎。

## Daemon

`falcon-daemon` 面向后台运行和远程控制。

主要组件：

| 组件 | 职责 |
|------|------|
| `DaemonManager` | 跨平台守护化、PID 文件、信号处理、Windows Service 支持 |
| `TaskStorage` | 任务存储和恢复 |
| `JsonRpcServer` | 通过 HTTP JSON-RPC 接收控制请求 |
| `XmlRpcServer` | 兼容 XML-RPC 控制接口 |
| `WebSocketServer` | 推送或实时交互能力 |

Daemon 持有 `DownloadEngine`，RPC 层只负责协议解析、权限校验和方法分发。具体下载仍由 core/protocols 完成。

## Desktop

`apps/desktop` 是 Qt6 桌面应用。

主要职责：

- 管理主窗口、侧边栏、顶部栏、状态栏和页面栈。
- 通过 `DownloadPage` 展示任务列表和进度。
- 通过 `SettingsPage` 管理运行时设置。
- 监听剪贴板 URL，并弹出添加下载对话框。
- 提供系统托盘、主题切换和窗口控制。
- 启动本地 IPC 服务接收浏览器扩展请求。

桌面端的 `MainWindow` 实现了 `IEventListener`，从下载引擎接收事件后更新 UI。由于事件可能来自非 UI 线程，UI 更新需要遵守 Qt 线程模型。

## Browser Extension

浏览器扩展位于 `apps/browser_extension`。

设计定位：

- 在浏览器侧捕获或提交下载 URL。
- 通过本地 HTTP/IPC 发送给桌面端。
- 不直接链接 C++ 库，也不承担下载调度。

典型链路：

```text
Browser Extension
  |
  | 本地 IPC/HTTP
  v
Desktop HttpIpcServer
  |
  | 转换为 IncomingDownloadRequest
  v
MainWindow / DownloadPage
  |
  | add_task + start_task
  v
DownloadEngine
```

## 入口选择

| 场景 | 推荐入口 |
|------|----------|
| 脚本、CI、服务器一次性下载 | CLI |
| 长期后台运行、远程控制、RPC 集成 | Daemon |
| 桌面交互、剪贴板监听、浏览器集成 | Desktop |
| 在其他 C++ 程序内复用下载能力 | 直接链接 `Falcon::core` 和所需能力库 |

## 横切关注点

- 配置：应用层负责读取和保存配置，核心层只接收明确的 `EngineConfig` 和 `DownloadOptions`。
- 日志：核心和协议层可以记录运行日志，但不决定用户界面呈现。
- 错误：核心/协议层抛异常或发事件，上层入口负责转成终端输出、RPC 错误或 UI 提示。
- 并发：任务并发由 `TaskManager` 控制，协议内部可以实现连接级并发，但应尊重 `DownloadOptions` 和全局限制。
