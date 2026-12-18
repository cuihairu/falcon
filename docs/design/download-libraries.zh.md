# Falcon 下载库分层与独立使用

[整体架构与模块边界](architecture.zh.md) · 设备互联统一规划为 `libs/connects` 和 `Falcon::connects`。

**2026-12-17 · 架构评审**　前四节按当前构建和源码整理。第 5 节起为拆库建议。配套阅读[下载核心架构与演进](download-core.zh.md)、[安装包说明](../zh/developer/packaging.md)。

## 1. 现在可以单独拿走什么

当前下载主链由 `Falcon::core`、`Falcon::protocols` 和默认装配目标 `Falcon::download` 组成。`Falcon::download` 可独立安装为 `FalconDownload` 包；应用通过 `create_download_engine()` 获得已注册构建启用处理器的引擎，无需自己注册 HTTP。包仍需由调用方提供构建时启用协议对应的第三方依赖。

| 使用目标 | 现在的最小选择 | 限制 |
|---|---|---|
| 直接使用默认下载能力 | `FalconDownload` 包中的 `Falcon::download` | 传输协议集合取决于构建选项；需提供对应第三方依赖 |
| 自己实现协议，复用 Falcon 队列、任务和事件 | Falcon::core | 新实现 `ITransferProtocol`，创建 `TransferSession` 后调用 `engine.register_protocol(...)`；已有内置处理器仍有旧接口，逐项迁移见 todo.md |
| 只用任务队列 | Falcon::core 中的 TaskManager | 接收 DownloadTask，执行时查找任务上的 handler，不能直接提交任意函数 |
| 使用内置 HTTP 下载 | Falcon::protocols 公开链接 Falcon::core | 需要编入 HTTP 处理器。仅链接不自动注册 |
| 只用 HTTP 传输，不使用任务模型 | 无独立安装目标 | HTTP 是并入 protocols 的 OBJECT 目标，处理器入口依赖 DownloadTask |
| 只复用分片和换源 | Falcon::protocols 中的 SegmentDownloader、SegmentedPuller | 有独立类，仍依赖现有任务和协议库 |
| 只复用配对、设备组和授权 | 相应实现也编入 Falcon::protocols | 暂无单独的设备互联安装包 |

## 2. 当前编译与链接关系

箭头表示左侧目标依赖右侧。图中略去可选第三方依赖和应用私有目标。构建时编入同一库不代表静态链接时每个对象文件都会进入最终程序。

```text
CLI ────────────────┬─▶ Falcon::download ──▶ Falcon::protocols ──▶ Falcon::core
Desktop、daemon ────┘                                                    ▲
                                                                         │
Falcon::storage ────────────────────────────────┤
Falcon::drives ─────────────────────────────────┤
falcon_task_files ──────────────────────────────┘
```

| 目标和源码 | 编入内容 | 边界 |
|---|---|---|
| [Falcon::core](../../libs/core/CMakeLists.txt) | DownloadEngine、DownloadTask、TaskManager、ThreadPool、ProtocolRegistry、EventDispatcher、日志、密码管理、版本 | C++17，依赖 Threads，按平台和配置使用系统库、spdlog、OpenSSL。无需 Qt、daemon 或协议实现 |
| [Falcon::scheduler](../../libs/scheduler/CMakeLists.txt) | 通用工作调度器 | 独立安装为 `FalconScheduler` 包；core 静态链接依赖 |
| [Falcon::download](../../libs/download/CMakeLists.txt) | 默认引擎装配和便捷入口 | 依赖 core 与 protocols；工厂注册当前构建启用的内置处理器，不依赖 daemon、账号或 connects |
| [Falcon::protocols](../../libs/protocols/CMakeLists.txt) | 内置处理器注册、协议插件、单源分段、多源分片、增量下载、文件哈希、设备身份、组同步、打洞和权限 | 公开依赖 core。协议按构建选项启用，HTTP [对象库](../../libs/protocols/plugins/http/CMakeLists.txt)不单独安装 |
| [Falcon::storage](../../libs/storage/CMakeLists.txt) | 资源浏览、存储预设和相关后端 | 不承担整个下载引擎的落盘和断点职责 |
| [Falcon::drives](../../libs/drives/CMakeLists.txt) | 网盘插件、链接识别、资源搜索 | 可按应用需要选择 |
| [falcon_task_files](../../libs/task_files/CMakeLists.txt) | 回收站文件操作 | 仓库内部静态目标 |
| [common](../../libs/common/CMakeLists.txt) | WebSocket 协议、daemon 管理与可选 RPC 客户端等多个目标 | 普通进程内下载无需启动 RPC 服务 |

应用装配位置见 [CLI](../../apps/cli/CMakeLists.txt)、[daemon](../../apps/daemon/CMakeLists.txt)、[Desktop](../../apps/desktop/CMakeLists.txt)。SDK 可在进程内使用，桌面应用的依赖不等同于 SDK 的最低依赖。

## 3. 为什么调用方向与链接方向不同

```text
应用创建 DownloadEngine，注册内置或自定义协议
  └─ add_task → ProtocolRegistry 选择处理器 → DownloadTask
      └─ start_task → TaskManager 优先队列 → 线程池
          ├─ ITransferSessionProvider → TransferSession::run(events, writes, cancelled)
          │   └─ 会话拥有单次尝试；事件经代次门进入任务状态
          └─ 尚未迁移的内置执行模式暂走旧 handler 路径（由 DLC-039 清除）
```

[引擎](../../libs/core/src/download_engine.cpp)通过注册表路由协议。新的自定义协议实现 [ITransferProtocol](../../libs/core/include/falcon/transfer_protocol.hpp)，只提供协议元数据、文件信息和会话工厂，不需继承旧 task/listener 虚表；`ProtocolRegistry` 内部适配到现有任务路由。内置协议尚未全部迁移，旧 `IProtocolHandler` 路径由 DLC-039 收敛。会话只接收执行代次参数、统一事件出口、写屏障和取消谓词，不持有 `DownloadTask`。

**调度分成两级**。例如队列中有十个文件，每个文件请求四个分段。[TaskManager](../../libs/core/src/task_manager_impl.hpp) 决定哪些文件先运行、同时运行几个；[HTTP 处理器](../../libs/protocols/plugins/http/http_handler.cpp)及分片执行器决定每个文件开几路、每段从哪里取。限制同时下载的文件数不能直接限定所有任务的总连接数。提取任务队列也不会自动获得独立的分片调度器。

## 4. 当前嵌入方式与验证

使用独立安装的包时，已有消费者目标可这样链接。使用仓库整体安装包时，改用 `find_package(Falcon CONFIG REQUIRED)`。仓库内部已有目标时可直接链接。

```cmake
# 自有协议或只使用核心任务模型
find_package(FalconCore CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Falcon::core)

# 需要内置协议时追加
find_package(FalconProtocols CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Falcon::protocols)

# 默认下载 SDK（独立安装时）
find_package(FalconDownload CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Falcon::download)
```

`FalconDownload` 会传递查找 `FalconCore` 与 `FalconProtocols`；这两个包各自传递展开其必要依赖。SDK 不启动 daemon、账号或互联服务。

内置协议示例与 [CLI 注册代码](../../apps/cli/src/main.cpp)一致。调用方必须保持引擎存活至任务结束，并处理任务错误。

```cpp
#include <falcon/download_engine.hpp>
#include <falcon/protocols/builtin_handlers.hpp>

void configure_engine(falcon::DownloadEngine& engine) {
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);
}

bool start_download(falcon::DownloadEngine& engine, const std::string& url) {
    auto task = engine.add_task(url, {});
    return task && engine.start_task(task->id());
}
```

注册应在引擎初始化时执行一次。自有 session-native 协议只依赖 core 头文件，以 `engine.register_protocol(std::make_unique<MyProtocol>())` 注入；参见[独立内存协议样例](../../libs/core/tests/unit/transfer_protocol_test.cpp)。内置协议使用 `register_builtin_handlers`，可用 [describe_builtin_protocols](../../libs/protocols/include/falcon/protocols/builtin_handlers.hpp) 检查当前构建的协议能力。

**自定义协议验证**　VS2026 Release，`falcon_core_tests` 构建通过；内存协议经新注册接口由 TaskManager 创建并运行 TransferSession，未知 scheme 明确抛出 `UnsupportedProtocolException`。协议接口与内置协议构建选项无关；测试不连接外网。

**2026-12-18 · 独立包验证**　Windows、VS2026、Ninja、Release，scheduler、core、protocols、download 分别由独立构建目录配置和安装。外部工程仅 `find_package(FalconDownload)`、链接 `Falcon::download`，从本机 HTTP 服务下载固定内容并逐字节校验成功；另一个外部工程独立消费 `FalconScheduler` 并成功提交、执行工作项。验证未覆盖 connects 包，BitTorrent 等启用协议仍需供应各自第三方依赖。

## 5. 首发目标边界

本项目尚未发布。上文中的包和示例仅描述当前源码，不约束新设计。允许直接替换 C++ API、ABI、插件虚表、命名、打包方式和数据格式，仓库内所有调用者一起更新。无需弃用周期、兼容别名、旧接口转接或旧断点转换。

| 目标 | 对外提供 | 独立验收 |
|---|---|---|
| Falcon::scheduler | 工作项、优先级、并发配额、取消与延迟重试 | 仅提交模拟工作，无 DownloadTask、URL 或协议依赖 |
| Falcon::connects | 设备身份、发现、通道、设备组和权限 | 无下载引擎、无账号时仍可配对、通信和撤权 |
| Falcon::download | 统一的下载 SDK，具备可直接使用的默认装配和可替换的来源、协议及输出接口 | 外部应用链接一个目标即可下载，不需要手动装配整个依赖图 |

engine、contracts、transfer、http、file_io 按职责组织代码和独立测试。可以用私有 CMake 目标强制隔离依赖。存在独立消费者时可直接提升为公开库。是否拆包由使用场景决定，不受旧 core、protocols 布局约束。

## 6. 一套执行模型

- 协议实现只接收会话参数、预算和取消信号，返回数据或协议原生结果。移除协议直接改写共享任务状态的职责。
- 引擎拥有单一事件流和状态机。桌面端、CLI 和 daemon 使用相同的应用命令。一次执行只允许一次终态提交。
- 新任务统一使用一套恢复模型，按执行方式保存区间或协议原生状态。测试新格式自身的崩溃恢复，无需双读双写旧格式。
- 直接替换旧实现并同步修改调用方。验收覆盖独立消费、真实下载、停机、故障恢复以及[Falcon RPC 对外契约](rpc-contracts.md)。
