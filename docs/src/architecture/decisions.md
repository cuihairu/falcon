# 架构决策

本文记录从当前代码可确认的边界，供实现和文档保持一致。未实现的方向应维护在 `todo.md` 或设计提案中，不在这里写成已交付能力。

## ADR-001：核心与协议实现分层

`Falcon::core` 定义任务、注册表和执行契约，不实现 HTTP、FTP 或 BitTorrent。`Falcon::protocols` 提供仓内协议实现；`Falcon::download` 提供默认工厂并装配构建启用的协议。只使用 core 的宿主必须自行注册协议。

## ADR-002：任务与执行尝试分开

`add_task()` 创建逻辑任务，`start_task(id)` 才提交执行。一次传输尝试有单独的 `TransferSession` 生命周期，并带执行代次。协议会话创建失败时任务明确失败，不回退到旧下载虚函数。

## ADR-003：应用状态经适配层表达

core 任务状态和事件供 CLI、daemon、desktop 等入口消费。RPC JSON、SQLite 记录和 UI 模型由各自适配层转换；任何一层的字段名或状态文本都不自动成为 core 序列化契约。回调线程由具体事件分发路径决定，UI 更新必须回到 UI 线程。

## ADR-004：三种不同扩展形态

- `libs/protocols/plugins/` 是随主构建编译的 C++ 协议源码，不是可独立下载的二进制插件包。
- `libs/storage/plugins/` 是随 `falcon_storage` 构建的 C++ resource browser provider，通过 `BrowserFactory` 使用。
- `plugins/drives/` 中的 provider 使用 `falcon/abi/drive_api.h` 定义的 C ABI，由 drives 插件加载器加载。

不能因为目录名都带 `plugins` 就认为它们共享 ABI、版本策略或安装机制。drives 的 C ABI 也不等于通用下载 SDK ABI。

## ADR-005：业务能力由宿主选择组合

普通下载依赖 download/core/protocols。设备连接、对象存储浏览、网盘、搜索、账号或 Swarm 等能力由相应应用或服务按需组合，不应成为每个嵌入式下载宿主的隐含依赖。构建选项开启某能力，也不表示相关远端服务已部署或授权策略已配置。

## ADR-006：能力状态以实际构建和运行配置为准

协议或模块可用性同时受 CMake option、依赖发现、target 构建、运行时注册与服务配置影响。用户文档不得只根据源码目录推断“已支持”。报告默认值时应对照根 CMake；报告某个发行包时应检查该包自己的配置和运行时能力。

## ADR-007：应用间共享代码下沉到库

跨多个应用复用的实现应位于 `libs/` 中的库或明确的服务接口，应用不应直接 include/编译另一个 `apps/*/src` 的内部实现。`libs/common` 和 `libs/task_files` 各自只承担其已定义的共享职责，不代表所有跨应用耦合都已清理；尚存依赖继续记录为开放工作。
