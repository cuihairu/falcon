# 架构总览

Falcon 是可嵌入的 C++17 下载引擎和一组使用该引擎的产品。桌面端可直接执行任务，也可以控制远程 Daemon。普通下载不要求注册账号或运行独立服务。

## 当前调用链

```text
Desktop（本机）/ CLI / Daemon
    → Falcon::download 创建 DownloadEngine，装配已启用的协议
    → TaskManager 以 Falcon::scheduler 调度执行
    → 协议创建 TransferSession，受流量、带宽及写入预算约束
    → 任务更新、事件广播和应用侧持久化

Desktop（远端）/ MCP → Daemon RPC → 引擎及可选 SQLite
设备业务 → Falcon::connects
多源候选与公告 → 可选的自托管 Swarm
```

## 演进方向

先收敛任务状态、持久化与停机顺序，再将自有产品和第三方应用接到统一的公共契约上。移动平台绑定、可配置的 SDK、媒体数据源、开发工具加速与多租户分发服务均是后续设计。当前可安装的下载包是 C++ 工厂和相关依赖。

## 继续阅读

- [模块边界](./modules.md)：每个 package 的职责、依赖和构建开关。
- [下载流程](./download-flow.md)：从 URL 到事件回调的完整生命周期。
- [数据模型](./data-model.md)：任务、选项、事件、资源和持久化记录的字段边界。
- [扩展点](./extensibility.md)：如何扩展协议、对象存储和上层入口。
- [RPC 与 IPC](./rpc-ipc.md)：Daemon RPC 与桌面端浏览器扩展 IPC 的边界。
- [运行时入口](./runtime.md)：CLI、Daemon、Desktop、浏览器扩展如何组合核心能力。
- [桌面下载后端：进程内 vs 纯 daemon 客户端](./desktop-backend-decoupling.md)：双后端现状、切换代价与验收线。
- [构建特性矩阵](./build-features.md)：CMake 开关、依赖和模块启用关系。
- [架构决策](./decisions.md)：当前已经落地或需要长期保持的设计约束。
