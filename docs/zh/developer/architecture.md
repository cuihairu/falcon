# 架构设计

Falcon 提供可嵌入的 C++ 下载库。Qt 桌面端、CLI 和 Daemon 都通过 `falcon::create_download_engine()` 装配当前构建的内置协议。应用按需组合设备互联、远程资源和服务。

## 库依赖关系

```text
Desktop (local), CLI, Daemon
    └── Falcon::download
        ├── Falcon::protocols ──→ Falcon::core
        └── Falcon::core ───────→ Falcon::scheduler

Desktop (remote) → RPC client → Daemon → engine / SQLite
Device features  → Falcon::connects
```

## 任务如何运行

1. `add_task` 创建任务，`start_task` 提交队列。TaskManager 通过独立的 Scheduler 调度。
2. 注册表匹配协议，执行器为本次尝试创建 TransferSession。会话使用数据流、带宽与写入预算，通过事件报告结果。
3. 事件带有执行代次与序号。会话内的检查不能保证异步监听器一定按同一顺序完成。持久化、重启和停机顺序仍在治理。
4. 桌面本地后端直接读取引擎。远程模式由目标主机维护任务和文件，客户端通过 WebSocket RPC 获取快照。Daemon 可启用 SQLite、MCP 和 Swarm 服务。

## 能力与规划

`libs/common` 提供 RPC 客户端、WebSocket 帧协议和服务公共能力，`task_files` 提供任务文件操作。资源浏览、网盘服务与设备配对不属于下载引擎的必选依赖。自托管 Swarm 可按配置发现来源，整文件校验不能替代分块可信证明。

当前对外下载入口是 C++ 库。移动端语言绑定、系统后台传输、播放器数据源、多租户分发与开发者工具加速均属规划。下文的稳定 C ABI 专指网盘插件。见[下载接口](../api/)与[协议扩展](./plugins)。

## 插件 ABI 边界

插件边界是稳定的 C 头文件 `libs/core/include/falcon/abi/drive_api.h`（兼容 C11；无 C++、
无 STL、无第三方头）。第三方网盘插件只需包含该头并导出 `falcon_plugin_entry`，可选导出 `falcon_plugin_set_host`，无需链接
`falcon_drives`。

### 扩展模型与所有权

三个目录树都使用了“插件”一词，但它们属于不同扩展模型，不能视为同一 ABI：

| 位置 | 契约与注册方式 | 版本策略 | 生命周期 |
| --- | --- | --- | --- |
| `libs/protocols/plugins/` | 由下载工厂注册的协议实现。新协议使用 ITransferProtocol 和 TransferSession。 | 随构建版本一起编译。 | 注册表持有实现，单次执行使用独立会话。 |
| `libs/storage/plugins/` | 仓内 C++ `IResourceBrowser` provider，按功能开关与依赖编入 `falcon_storage`；`BrowserFactory` 只注册一次内置 factory，调用方取得并拥有 `unique_ptr<IResourceBrowser>` 实例。 | 没有运行时插件版本。修改 C++ 接口时，库与消费者须一起重编。 | `BrowserFactory` 持有 factory 回调；每个调用方持有自己的浏览器实例。这些 provider 不是运行时加载模块。 |
| `plugins/drives/` | 运行时 `MODULE`，实现 `falcon/abi/drive_api.h` 的 C11 契约；导出 `falcon_plugin_entry`，并可接收 `falcon_plugin_set_host`。`PluginLoader` 校验 manifest 和服务表。 | 加载时校验 `abi_version` 主版本。兼容字段只追加在尾部，可选能力通过 `extension(id)` 查询；破坏性变更提升 `FALCON_PLUGIN_ABI_MAJOR`。descriptor 的 `version` 是 provider 版本，不是 ABI 版本。 | 进程级 `PluginLoader` 持有原生动态库句柄。首次访问前注入宿主服务。调用 `PluginLoader::reload()` 或进程退出前，必须销毁全部插件实例并释放服务表/descriptor 指针。 |

`libs/protocols/plugins/` 与 `libs/storage/plugins/` 是源码目录，不是动态插件包；实现依赖进程内 C++ 引擎或存储契约，随仓库同版本构建。`plugins/drives/` 跨越独立版本化的 C ABI，允许第三方 provider 单独分发。除非 provider 的实际 ABI 和依赖模型改变，不应为了统一目录命名而合并这些边界。

### 发现与加载

门面在启动时（或 `PluginLoader::reload()` 时）按以下顺序发现插件：
1. 环境变量 `FALCON_PLUGIN_DIR`（跨平台路径列表）；
2. 可执行文件同级的 `falcon/plugins` 与 `plugins` 目录；
3. 编译期安装目录（`FALCON_PLUGIN_DEFAULT_DIR`）。

MODULE 的入口和可选宿主注入函数如下：

```c
const falcon_plugin_manifest* falcon_plugin_entry(uint32_t abi_version);
void falcon_plugin_set_host(const falcon_host_api* host);
```

`falcon_plugin_entry` 返回静态 manifest，含一个或多个服务描述符。加载器用
`FALCON_PLUGIN_ABI_COMPATIBLE()` 校验（只看主版本），要求稳定名称与完整服务表，并在
插件导出宿主注入函数时调用 `falcon_plugin_set_host`。加载失败只记录到
`PluginLoader::errors()`，不终止进程；门面随后降级为“仅自定义插件”（网盘）、“无引擎”
（搜索）或“未初始化”（配置）。

### 动态分发与插件市场

`plugins/drives` 的 C ABI 是独立分发网盘和资源搜索插件的边界。`libs/storage/plugins/`
和 `libs/protocols/plugins/` 是仓内 C++ 实现，不兼容作为市场二进制独立分发。

仓库已经包含签名 manifest 校验、包哈希与 ABI 检查、暂存与安装文件移除、独立 updater
可执行程序、权限存储与门控，以及针对本地签名索引的桌面安装流程。远程目录浏览和桌面
端到端安装/更新流程仍待完成。目录、包格式、信任模型和分阶段验收见[插件目录设计](https://github.com/cuihairu/falcon/blob/main/docs/design/plugin-marketplace.zh.md)。新下载的原生库会暂存到后续进程启动时使用，不会热加载进当前进程。

### 稳定性规则

- 跨界数据只用定长整数、指针，以及 `falcon_str` / `falcon_kv` / `{ptr,count}` 的 POD 视图。
  绝不出现 `std::string`、`vector`、`map` 或 C++ 类。
- 插件分配并交给宿主的内存必须用 `host->allocate`，经 `host->deallocate` 或服务的
  `free_*` 回调释放；跨 CRT 不会出现 `malloc`/`free`、`new`/`delete` 错配。
- 每个 ABI 结构体首字段是 `abi_version`；次版本追加只在尾部。新能力通过
  `extension(id)` 查询，而不是扩充函数表。
- 破坏性变更提升 `FALCON_PLUGIN_ABI_MAJOR`，不兼容插件被拒绝加载。

### 作者工具与宏的使用边界

`falcon/abi/marshal.hpp` 与 `falcon/abi/plugin_helpers.hpp` 是**内侧**的 header-only 工具，
不属于 ABI：提供 `view/copy`、`StringArena::allocate<T>()`、`HostApi` 注入槽、
`ArenaRegistry`（按输出地址隔离每批结果）、`fill_kv_array()`、
`invoke_or/invoke_void()` 异常隔离，以及 `FALCON_PLUGIN_DEFINE_ENTRY*()` 入口生成宏。

宏只用于生成那两个固定导出符号；ABI 结构体、vtable 字段、内存所有权与生命周期
仍显式写在 C 头里，不用宏掩盖。这样第三方既能用 C 头独立实现插件，也能用工具箱
少写重复样板，而不会把 C++ 类型偷偷带回边界。Windows 侧插件用
`WINDOWS_EXPORT_ALL_SYMBOLS` 或 `.def` 导出符号。

### 服务与宿主能力

定义三类服务：`FALCON_SERVICE_CLOUD_STORAGE`、`FALCON_SERVICE_RESOURCE_SEARCH`、
`FALCON_SERVICE_CONFIG_STORAGE`。`plugins/drives/` 的内置插件把这些内部 C++ 实现适配为
同一套 ABI 函数表。

`falcon_host_api` 是**反向通道**：宿主把自己的能力注入插件，暴露 `allocate`/`deallocate`、
`http_get`/`http_post`、`log` 与 `extension`。HTTP 回调由 `falcon_protocols` 基于既有 curl
依赖实现（`libs/protocols/src/host_api.cpp`），由桌面应用在插件加载前注入。插件可通过宿主发起 HTTP 请求。

由于 `falcon::detail` 的注入状态是 `inline` 静态对象，每个 DLL 各持一份副本。驱动插件
内部失败路径的测试调用 C ABI 配置服务的 `set_injection`，而不能在测试可执行文件中
使用 `falcon::detail::ScopedInjection`。
