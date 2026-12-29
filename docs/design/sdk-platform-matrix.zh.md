# SDK 依赖边界与平台支持矩阵（MOB-001）

**2026-12-29 · 衔接 [ARCH-027 模块与依赖方向](../../src/architecture/modules.md) 与 [公共 SDK 设计](sdk-platform.zh.md)**

本页给出可核对的公共下载 SDK 依赖边界、平台支持矩阵和未验证项。结论以本机可复现的构建/运行证据为准，不把“代码可编译”写成“真机已验证”。

## 1. 依赖边界

公共入口为安装后的 `<falcon/download.hpp>` 与 CMake 目标 `Falcon::download`（由 `FalconConfig.cmake` 导出）。公共 API 与内部实现边界由 `scripts/verify_sdk_public_headers.py` 守卫：消费工程只直接 `#include <falcon/...>` 白名单公共头，公共头不得引用 `../src/`、`falcon/daemon/`、`falcon/rpc/`、`falcon/drives/` 或 `falconnects/`，且全部公共头在仅有 `-I<install>/include`（MSVC 加 `/utf-8`）条件下自包含编译通过；`*_impl.hpp` 仅留在 `libs/*/src/` 不安装（`falcon/detail/` 仅允许被已安装头间接包含，不作为消费方直接入口）。最小 HTTP 消费工程见 [`examples/sdk_minimal_http`](../../examples/sdk_minimal_http)，只写：

```cmake
find_package(Falcon CONFIG REQUIRED)
target_link_libraries(sdk_minimal_http PRIVATE Falcon::download)
```

`Falcon::download` 的链接闭包仅允许：

| 类别 | 允许目标 | 说明 |
|---|---|---|
| Falcon 内部 | `Falcon::download` → `Falcon::core`、`Falcon::protocols`；`Falcon::core` 的 link-only `Falcon::scheduler` | 任务/引擎、调度、协议注册与 HTTP/HTTPS 处理器 |
| 系统/第三方 | `Threads`、构建启用的 `spdlog`、`nlohmann_json`、`CURL`、`OpenSSL`（以及插件私有依赖） | 由 `FalconConfig.cmake` 按构建能力声明 |

明确禁止进入最小链接闭包：

- `Qt6::*` 与桌面目标（`falcon_desktop_*`、`falcon-desktop`）
- Daemon / RPC 目标（`falcon_daemon_core`、`falcon_daemon_rpc`、`falcon_daemon_rpc_client`、`Falcon::daemon_core`）
- 设备互联与账号目标（`falcon_connects`、`falcon_account_device_client`、`falcon_swarm_client`）
- 任务文件与资源/市场目标（`falcon_task_files`、`falcon_drives`）

公共 API 的版本兼容规则（允许追加、禁止删除或改签名、基线比对与历史示例编译回归）见 [SDK API 兼容规则](sdk-api-compatibility.zh.md)；实例配置的未知字段、冲突与缺失依赖诊断见 [SDK 实例配置与诊断](sdk-instance-config.zh.md)；逐层能力查询与任务准入见 [SDK 分层能力查询](sdk-capability-query.zh.md)；禁用模块的零活动验证见 [禁用模块隔离](sdk-disabled-module-isolation.zh.md)；官方网络阻断与自有源下载见 [阻断官方网络](sdk-official-network-blocked.zh.md)；发现/下载/公告/上传角色分离见 [会话角色分离](sdk-session-roles.zh.md)；多实例隔离见 [多实例配置隔离](sdk-multi-instance-isolation.zh.md)；CLI/daemon/桌面三入口同用例验收见 [统一下载契约](sdk-unified-download-contract.zh.md)；移动端最小与扩展协议构建配置见 [移动端协议配置](sdk-mobile-protocol-configs.zh.md)；包体积、冷启动、内存与传输基准见 [SDK 构建组合基准](sdk-build-benchmarks.zh.md)；版本化 C11 ABI 契约见 [版本化 C ABI](sdk-c-abi.zh.md)；C++/C/移动端示例独立运行见 [接入示例验收](sdk-language-examples.zh.md)。

自动守卫：

- `scripts/check_sdk_dependency_direction.py`（DLC-108b）：校验 `falcon_download` 不传递依赖 `falcon_connects` 等；
- `scripts/check_cmake_dependency_direction.py`（ARCH-027）：按实际 `target_link_libraries` 计算传递闭包，禁止跨层依赖；
- `scripts/verify_sdk_minimal_consumer.py`（MOB-001）：校验示例只包含已安装公共头、链接闭包 clean、平台矩阵字段完整；配合 `examples/sdk_minimal_http` 写出真实 `sdk_link_closure.txt`，由独立安装前缀构建并运行消费程序。

## 2. 平台支持矩阵

四态定义（SDK-024，机器可读清单见 [`sdk-platform-matrix.json`](../performance/sdk-platform-matrix.json) 并由 `scripts/verify_sdk_platform_matrix.py` 守卫）：

| 状态 | 含义 |
|---|---|
| 编译成功（`compile_verified`） | 本机或 CI 实际完成该平台工具链的配置与编译；不代表样例运行或真机可用 |
| 样例运行（`sample_run_verified`） | 实际在该平台构建并运行了独立公共头 SDK 消费样例或核心/daemon 测试；不代表真机验证 |
| 真机验证（`device_verified`） | 在目标真机或目标系统图形/沙箱会话中完成安装、运行与权限行为验收 |
| 未测（`untested`） | 当前环境缺少对应工具链、系统或真机，保持未测，不作为支持承诺 |

下表沿用“构建已验证 / 运行已验证 / 未验证项”列，并满足 `样例运行 ⇒ 编译成功`、`真机验证 ⇒ 样例运行` 的证据蕴含关系；当前没有任何平台标记为真机验证。

| 平台 | 目标架构 | 最低系统/工具链（拟定基线） | 构建已验证 | 运行已验证 | 主要依赖 | 未验证项 |
|---|---|---|---|---|---|---|
| Windows | x86_64 | Windows 10 1809+，MSVC C++17（本机 19.51） | ✅ Ninja Release/Debug | ✅ 独立消费工程与桌面/核心测试 | WinSock2、OpenSSL/CURL（可选） | ARM64、MSI 安装包内 SDK 消费 |
| Linux | x86_64 | glibc 2.31+ / Ubuntu 22.04+，GCC 13 C++17 | ✅ GCC 13.3 | ✅ 核心与 daemon 测试历史基线 | pthread、OpenSSL/CURL（可选） | ARM64/aarch64 真机、AppImage 内消费 |
| macOS | x86_64 / arm64 | macOS 12+，Apple Clang C++17 | ⚠ CI 曾因 runner 容量未获取而失败 | ⚠ 未在本机验证 | Foundation（宿主侧）、OpenSSL/CURL（可选） | 双架构产物、代码签名与 DMG 消费 |
| Android | arm64-v8a（计划），armeabi-v7a（暂不承诺） | Android API 24+，NDK r26+（拟定） | ❌ 未验证 | ❌ 未验证 | NDK STL、系统网络栈；**无 Qt/Daemon** | JNI/Kotlin 示例、AAR、后台执行（MOB-011/014） |
| iOS | arm64（设备与模拟器） | iOS 15+，Xcode 15+（拟定） | ❌ 未验证 | ❌ 未验证 | Foundation、系统网络栈；**无 Qt/Daemon** | XCFramework、Swift 示例、沙箱下载（MOB-012/015） |
| HarmonyOS | arm64-v8a（计划） | HarmonyOS API 10+，DevEco/Native C++（拟定） | ❌ 未验证 | ❌ 未验证 | Native C++ 运行时；**无 Qt/Daemon** | HAR、ArkTS 绑定、request.agent（MOB-013/016） |

## 3. 协议与构建组合

[`CMakePresets.json`](../../CMakePresets.json) 定义三组可复现预设，`scripts/generate_sdk_build_manifest.py` 从实际 Ninja 构建规则与消费链接闭包生成 JSON 清单（参见 [sdk-preset-lite-manifest.json](../performance/sdk-preset-lite-manifest.json)）：

| 预设 | 说明 | 验证状态 |
|---|---|---|
| `sdk-lite` | 仅 HTTP/HTTPS，关闭 Daemon/Desktop/CLI/其他协议与浏览器 | ✅ 本机 Windows MSVC Ninja Release 构建 + 安装 + 源码树外消费运行，清单已归档 |
| `sdk-extended` | 继承 `sdk-lite`，开启 FTP/WebDAV/Metalink 与资源浏览器 | ⚠ 预设与守卫已验证，未生成独立清单 |
| `sdk-full` | 全部应用与默认插件 | ⚠ 树内全量构建验证，未生成独立清单 |
| `mob-lite` | 继承 `sdk-lite`，面向移动端的仅 HTTP/HTTPS 配置 | ✅ 本机 Windows MSVC Ninja Release 构建 + 安装 + 能力探针运行，产物大小已归档（MOB-010） |
| `mob-extended` | 继承 `mob-lite`，加 FTP/WebDAV/Metalink | ✅ 本机 Windows MSVC Ninja Release 构建 + 安装 + 能力探针运行，产物大小已归档（MOB-010） |

| 组合 | 编译开关 | 默认 | 依赖增量 | 验证状态 |
|---|---|---|---|---|
| Lite（最小 HTTP/HTTPS） | `FALCON_ENABLE_HTTP=ON`，其余协议 OFF | 构建配置决定 | `Falcon::core`、`Falcon::protocols`、`Falcon::scheduler`（link-only）、CURL/OpenSSL（若启用） | ✅ 独立消费工程构建并运行 |
| 扩展协议 | `FALCON_ENABLE_FTP/BITTORRENT/SFTP/WEBDAV/ED2K/HLS/DASH/METALINK/THUNDER/QQDL/FLASHGET` | OFF | 对应插件与第三方库（libssh2、libtorrent、expat 等） | ⚠ 树内全量构建验证，未做逐插件最小组合矩阵 |
| 持久化/设备/媒体 | `FALCON_ENABLE_CONFIG_MANAGER`、`falconnects`、媒体与缓存模块 | 视产品构建 | SQLite、设备加密通道、媒体组件 | ⚠ 仅桌面/daemon 宿主形态验证，不属于最小 SDK 闭包 |

最小包不得因为链接 `Falcon::download` 而拉入 Qt、Daemon、设备互联或账号客户端；消费侧链接闭包由 `examples/sdk_minimal_http/CMakeLists.txt` 在配置期输出，并由 `verify_sdk_minimal_consumer.py --closure` 校验。

## 4. 验收命令

```bash
# 静态边界与矩阵检查（可加入 CTest）
python3 scripts/verify_sdk_minimal_consumer.py --self-test
python3 scripts/verify_sdk_minimal_consumer.py --repo .

# 真实独立安装 + 消费工程（Windows/MSVC 需先进入 VS 开发环境）
cmake --build <build>
cmake --install <build> --prefix <prefix>
cmake -S examples/sdk_minimal_http -B <consumer-build> -DCMAKE_PREFIX_PATH=<prefix>
cmake --build <consumer-build>
python3 scripts/verify_sdk_minimal_consumer.py --closure <consumer-build>/sdk_link_closure.txt
<consumer-build>/sdk_minimal_http
```

## 5. 未决与后续

- 交叉编译工具链（Android NDK / Xcode / HarmonyOS SDK）与真机验证属于 MOB-011/012/013，本机不具备环境，保持“未验证”。
- 版本化 C ABI（MOB-006）已交付，契约、结构体演进、UTF-8、内存所有权与回调注销规则见 `docs/design/sdk-c-abi.zh.md`；移动端执行后端（MOB-002/003）尚未完成。
- 本页的公共头白名单新增 `<falcon/abi/sdk_abi.h>`，其消费侧链接闭包与最小 SDK 一致（仅 `Falcon::download` 闭包，不含 Qt/Daemon/RPC）。
- 平台最低系统版本为拟定基线，待各端工具链就绪后以实测结果修订。
