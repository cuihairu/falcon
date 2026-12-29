# MOB-006 版本化 C ABI 契约

## 1. 目标与边界

`<falcon/abi/sdk_abi.h>` 是面向纯 C11 调用方（以及 Swift / Kotlin-Native / Rust 等无 C++ 运行时宿主）的稳定二进制契约，与插件 ABI `<falcon/abi/drive_api.h>` 独立演进。实现位于 `libs/download/src/sdk_abi.cpp`，编入 `falcon_download`，因此消费方链接闭包与 `MOB-001` 最小 HTTP SDK 一致，不引入 Qt、Daemon、RPC、设备互联或任务文件模块。

调用方只需要 C11 编译器和 `<falcon/abi/sdk_abi.h>`；所有 C++ 异常（包括 `FalconException`、`std::exception` 与非标准异常）在 wrapper 边界统一映射为 `int32_t` 错误码，异常绝不跨 ABI。

## 2. 版本与结构体演进

| 项 | 规则 |
|---|---|
| 版本编码 | `FALCON_SDK_ABI_VERSION = (MAJOR << 16) \| MINOR`，当前 `1.0`；`FALCON_SDK_ABI_COMPATIBLE(v)` 只比较主版本 |
| 版本协商 | `falcon_sdk_abi_version()` 返回库编译版本；`falcon_sdk_abi_compatible(caller)` 返回 `FALCON_SDK_OK` 或 `FALCON_SDK_ERR_INCOMPATIBLE_ABI`；`falcon_sdk_engine_options.abi_version` 为 0 或当前版本，否则创建失败 |
| 结构体尺寸 | 所有调用方分配的结构体首字段为 `uint32_t size`；库接受 `size >= V1 最小尺寸` 的输入，尾部新增字段只追加不改旧布局 |
| 输出截断 | 输出结构体写入 `min(caller_size, library_size)` 字节并将实际写入值回写 `size`。旧调用方 + 新库只读自己的 V1 字段；新调用方 + 旧库通过回写 `size` 识别不支持的新字段 |
| 快照 V1/V2 | `FALCON_SDK_TASK_SNAPSHOT_V1_SIZE` 截止 `error_message`；当前结构体追加 `generation`/`revision`；`falcon_sdk_snapshot_array.item_size` 同样按调用方尺寸逐项填充 |

破坏性变更必须提升 `FALCON_SDK_ABI_MAJOR`；能力扩展只能追加尾部字段或新增函数。

## 3. 字符串、UTF-8 与错误码

- `falcon_sdk_str { const char* data; uint32_t size; }`：UTF-8 字节视图，不保证 NUL 结尾；`data == NULL` 时 `size` 必须为 0。输入视图只在调用期间有效，库不保留指针。
- wrapper 对每个输入视图执行严格 UTF-8 校验：拒绝截断序列、超长编码、UTF-16 代理项与大于 U+10FFFF 的码点，非法输入返回 `FALCON_SDK_ERR_INVALID_ARGUMENT`。
- 错误码：`OK=0`、`INVALID_ARGUMENT=-1`、`INCOMPATIBLE_ABI=-2`、`STRUCT_TOO_SMALL=-3`、`NOT_FOUND=-4`、`UNSUPPORTED_PROTOCOL=-5`、`INVALID_STATE=-6`、`OUT_OF_MEMORY=-7`、`INTERNAL=-8`、`CALLBACK_REGISTERED=-9`。`falcon_sdk_error_string()` 返回库内静态只读描述，调用方不得释放。
- 非 ASCII 路径在 Windows 宿主上仍受引擎现有 ANSI 代码页转换能力约束；ABI 层只保证 UTF-8 视图校验与传递，不改变底层文件系统的编码限制。

## 4. 内存所有权

- `falcon_sdk_engine*` 与 `falcon_sdk_listener*` 是不透明句柄，由库创建、由 `falcon_sdk_engine_destroy()` / `falcon_sdk_engine_unregister_callbacks()` 释放；`destroy(NULL)` 与 `unregister(NULL)` 安全。
- 库分配的字符串、协议数组、快照数组及其内嵌字符串必须使用 `falcon_sdk_free` / `falcon_sdk_string_free` / `falcon_sdk_string_array_free` / `falcon_sdk_snapshot_array_free` 释放，禁止跨 CRT 用 `free`/`delete`。
- 引擎销毁前先注销全部监听并等待在途回调退出；调用方应在 `unregister_callbacks()` 返回后再释放 `user_data`。

## 5. 回调与注销规则

`falcon_sdk_callbacks { size; on_status; on_error; user_data; }` 在引擎内部事件线程执行：

1. 禁止在回调内调用 `falcon_sdk_engine_destroy()` 或 `falcon_sdk_engine_unregister_callbacks()`（会与事件分发器的 `listeners_mutex_` 形成自锁）。
2. `falcon_sdk_engine_unregister_callbacks()` 先从事件分发器移除监听器（`EventDispatcher` 在整个 `process_event` 循环持有锁，因此返回时已 draining 在途回调），之后再置 `alive=false` 并释放令牌；避免持 `state->mutex` 去获取 `listeners_mutex_` 造成锁序反转。
3. 注销返回后保证不再触发任何回调；`examples/sdk_c_abi/main.c` 通过第二次真实下载验证事件计数增量恒为 0。

## 6. 验收与证据

| 测试 | 覆盖 |
|---|---|
| `SdkCAbiTest.VersionAndErrorCodes` | 版本宏、兼容判定、错误字符串 |
| `SdkCAbiTest.StructSizeEvolutionBothDirections` | 过小结构体拒绝、未来更大结构体兼容、V1 快照 + V1 快照数组 + V2 快照尺寸回写 |
| `SdkCAbiTest.Utf8ValidationAndExceptionIsolation` | 非法 UTF-8 拒绝、合法 UTF-8 接受、空指针/非法状态返回错误码且无异常外泄 |
| `SdkCAbiTest.CallbackRegistrationAndDeregistration` | 回调注册、异步状态事件、注销后零事件、尺寸校验 |
| `MOB-006.CAbiSelfTest` / `CAbiStaticGuards` | 契约静态守卫、纯 C11 `-std=c11 -pedantic-errors -Werror`（MSVC `/std:c11 /W4 /WX`）编译头/示例/旧版 V1 调用方 TU |
| `MOB-006.CAbiRuntime` | 本地回环 HTTP 服务 + 纯 C 示例离线 ABI 检查、两次真实下载 SHA-256 一致与回调注销验证 |

纯 C 示例 `examples/sdk_c_abi/main.c` 只 `#include <falcon/abi/sdk_abi.h>`，链接 `Falcon::download`，不依赖任何 C++ 头或 STL。验收命令：

```bash
python3 scripts/verify_sdk_c_abi.py --self-test
python3 scripts/verify_sdk_c_abi.py --repo .
python3 scripts/verify_sdk_c_abi.py --run-example <build>/bin/sdk_c_abi_example --work-dir <tmp>
ctest -L MOB-006 --output-on-failure
```
