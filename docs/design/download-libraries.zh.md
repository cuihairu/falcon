# Falcon 下载库分层与独立使用

[架构与愿景](architecture.zh.md) · [执行与恢复](download-core.zh.md) · [公共 SDK 提案](sdk-platform.zh.md)

## 1. 现在可以单独拿走什么

| 目的 | CMake 目标 | 边界 |
|---|---|---|
| 嵌入带内置协议的下载引擎 | `Falcon::download` | 使用下载工厂自动装配本次构建的协议 |
| 自行注册协议 | `Falcon::core` | 直接构造 DownloadEngine 不会加载内置处理器 |
| 访问内置协议实现 | `Falcon::protocols` | 对已有引擎显式注册，避免重复注册 |
| 通用工作队列 | `Falcon::scheduler` | 独立调度优先级、并发、取消和重试 |
| 设备发现、配对与通道 | `Falcon::connects` | 可独立使用，由需要设备能力的宿主链接 |

## 2. 当前编译与链接关系

```text
Falcon::download ─┬─→ Falcon::core → Falcon::scheduler
                  └─→ Falcon::protocols → Falcon::core
Falcon::connects      独立目标
```

构建启用的协议会带入相应第三方依赖。Qt、账号、Daemon 和 Swarm 服务不属于基础下载的必需运行环境。

## 3. 为什么调用方向与链接方向不同

core 定义协议和会话接口，protocols 实现接口。工厂向引擎的注册表装入处理器。执行期间由 TaskManager 选择协议会话并提交工作项，core 不需要反向链接具体协议。任务并发、单任务数据流、写入队列和带宽分别受预算约束。

## 4. 当前嵌入方式与验证

单独安装下载包时使用下面的写法。整体安装仓库时把第一行替换为 `find_package(Falcon CONFIG REQUIRED)`。宿主目标须先定义。

```cmake
find_package(FalconDownload CONFIG REQUIRED)
target_link_libraries(my_app PRIVATE Falcon::download)
target_compile_features(my_app PRIVATE cxx_std_17)
```

```cpp
#include <falcon/download.hpp>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    auto engine = falcon::create_download_engine();
    if (!engine->is_url_supported(argv[1])) return 3;
    auto task = engine->add_task(argv[1]);
    if (!task || !engine->start_task(task->id())) return 4;
    task->wait();
    return task->status() == falcon::TaskStatus::Completed ? 0 : 1;
}
```

这是阻塞式命令行示例。GUI 应将等待移出主线程，保留引擎至任务结束，并在监听对象销毁前注销回调。完整的外部消费测试见 [CMake 工程](../../libs/download/tests/consumer/CMakeLists.txt) 与[逐字节验证](../../libs/download/tests/consumer/main.cpp)。自有协议通过 [ITransferProtocol](../../libs/core/include/falcon/transfer_protocol.hpp) 注册，参考[内存协议测试](../../libs/core/tests/unit/transfer_protocol_test.cpp)。

## 5. 首发目标边界

现有 C++ 工厂提供下载能力。统一的跨产品配置接口、稳定的通用 C ABI、Swift/Kotlin/ArkTS 绑定和移动端后台宿主仍在规划中。变更时同时验证安装消费、仓库内调用方、已有断点和存储迁移。网盘插件的 ABI 有独立版本约定。

## 6. 一套执行模型

下载任务由 TaskManager 通过 Scheduler 调度。TransferSession 处理协议数据，TransferEventGate 在单次执行内检查任务、代次和事件顺序，写屏障协调暂停、取消和收尾。引擎事件派发、持久化和外部通知仍有独立的顺序与可靠性问题，见 [ARCH-011 至 ARCH-015](architecture-review-2026-12-27.md)。[媒体接口](media-streaming.zh.md)及[开发者工具](developer-acceleration.zh.md)是后续使用场景。
