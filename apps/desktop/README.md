# Falcon Desktop

Qt 6 桌面端可在本机管理任务，也可以使用远端 Daemon。窗口和页面负责交互，下载请求经过 [DownloadService](src/services/download_service.cpp) 和 [IDownloadBackend](src/services/download_backend.hpp)。

| 模式 | 数据与执行位置 | 接入方式 |
|---|---|---|
| 本机 | 桌面进程内执行，文件保存在本机 | [下载工厂](../../libs/download/include/falcon/download.hpp) |
| 远端 | 任务、文件与可选 SQLite 历史保留在目标主机 | [WebSocket RPC 客户端](../../libs/common/src/websocket_rpc_client.cpp) |

两种模式的创建、回收站和快照同步行为仍有差异，见 [ARCH-019/020](../../todo.md#架构治理)。远程任务的文件路径属于远端节点。浏览器扩展接入说明见[扩展文档](../browser_extension/README.md)。

## 构建与验证

按[根构建指南](../../BUILD.md)准备 Qt6 和 Qt6Keychain。从仓库根目录配置 `FALCON_BUILD_DESKTOP=ON`，构建 `falcon-desktop`。UI 测试依赖相同 Qt 运行库和可用的平台插件。若加载失败，请先核对 CMake 选中的 Qt 前缀和运行时库版本是否一致。

[交互原型](../../docs/design/ui-next/index.html)用于视觉比对，实际验收见 [UI-RD-002](../../todo.md#桌面界面)。[整体架构](../../docs/design/architecture.zh.md) · [Apache 2.0](../../LICENSE)
