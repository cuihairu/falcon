# SDK-022 C++ / C / 移动端接入示例独立运行

## 1. 范围

三个独立消费工程均只通过 `find_package(Falcon CONFIG REQUIRED)` 与 `Falcon::download` 消费安装后的 SDK，不包含任何源码树路径或 `add_subdirectory`，也不链接 Qt、Daemon、RPC、设备互联或任务文件：

| 语言/场景 | 工程 | 公共头 | 验证内容 |
|---|---|---|---|
| C++17 | `examples/sdk_minimal_http` | `<falcon/download.hpp>` | 工厂创建、HTTP/HTTPS 支持、Pending 任务创建与丢弃、优雅关闭 |
| 纯 C11 | `examples/sdk_c_abi` | `<falcon/abi/sdk_abi.h>` | ABI 版本、结构体尺寸演进、UTF-8 与错误码、任务控制/快照、回调注销 |
| 移动端能力 | `examples/sdk_mobile_capabilities` | `<falcon/download.hpp>` 等 | 按构建配置核对声明协议、URL 支持与禁用协议准入拒绝 |

三者均在配置期解析 `Falcon::download` 的实际接口链接闭包并写入 `sdk_link_closure.txt`。

## 2. 守卫与运行验证

`scripts/verify_sdk_language_examples.py` 提供四种模式：

- `--self-test`：契约允许 2/2、禁止 7/7（源码树相对路径、C++ 头泄漏、错误链接目标、非法闭包等）。
- `--repo <root>`：三个示例的可移植性与闭包静态检查。
- `--run-build <build> --work-dir <dir>`：运行树内已构建的三个可执行文件并核对链接闭包；移动端期望协议集由 `CMakeCache.txt` 的 `FALCON_ENABLE_*` 开关推导，避免把全量构建误判为 `mob-lite`。
- `--install <prefix> --repo <root> --work-dir <dir> [--expected-protocols <csv>]`：把三个消费工程复制到独立临时目录（纯 C 工程生成独立 C11 `CMakeLists.txt`），仅以 `CMAKE_PREFIX_PATH` 指向安装前缀完成 configure / build / run，并核验闭包。

Windows MSVC 多配置生成器需用 `--config Release` 构建消费工程，以与 Release 安装库 `_ITERATOR_DEBUG_LEVEL` 匹配；脚本同时注入 vcpkg `OPENSSL_ROOT_DIR`。

## 3. 实测结果

- CTest `SDK-022` 标签 3/3 通过（`ExamplesSelfTest`、`ExamplesPortabilityClean`、`ExamplesRuntime`）。
- 以本机 Release 安装前缀 `falcon-sdk022-install` 独立复跑三工程：C++ 输出 `MOB-001 SDK minimal consumer OK`、C11 输出 `MOB-006 C ABI offline OK`、移动端输出 `MOB-010 capabilities=8; probes=7`，闭包均仅含 `Falcon::download → Falcon::core → Falcon::protocols → Falcon::scheduler` 加第三方/系统库。
- 连同 `MOB-006`、`MOB-001`、`MOB-010`、`SDK-001`、`SDK-010`、`SDK-012`、`SDK-023`、`SDK-024`、`DLC-080` 的相关回归共 27/27 通过。

本页只证明本机 Windows x86_64 宿主上的编译、链接与运行；移动端交叉编译与真机结果仍属 `MOB-011/012/013`。
