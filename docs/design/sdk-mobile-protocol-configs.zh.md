# 移动端最小协议构建配置（MOB-010）

**2026-12-29 · 衔接 [SDK 依赖边界与平台矩阵](sdk-platform-matrix.zh.md)、[SDK-003 编译裁剪](../../scripts/verify_sdk_build_trimming.py) 与 [SDK-005 分层能力查询](sdk-capability-query.zh.md)**

移动端宿主通过公共下载 SDK 按需选择协议组合，不嵌入 Daemon、桌面或 CLI。本页定义两组面向移动端的构建配置与可复现验收口径；跨编译器交叉编译、真机与后台执行仍属 MOB-011/012/013/014/015/016，不在此处推断。

## 1. 构建配置

`CMakePresets.json` 新增两组预设（均继承 `sdk-lite`，关闭 Daemon/Desktop/CLI/Swarmd、资源浏览器、云存储、资源搜索与加密配置管理）：

| 预设 | 协议开关 | 运行时声明协议 |
|---|---|---|
| `mob-lite` | `FALCON_ENABLE_HTTP=ON`，其余协议 OFF | `["http"]`（覆盖 http/https） |
| `mob-extended` | 继承 `mob-lite` + `FTP=ON`、`WEBDAV=ON`、`METALINK=ON` | `["ftp", "http", "metalink", "webdav"]` |

## 2. 验收契约

`scripts/verify_mobile_protocol_configs.py` 对每组配置执行：

1. 使用对应预设配置、构建和安装 SDK，并对 `falcon_download` / `falcon_protocols` / `falcon_core` / `falcon_scheduler` 的 Ninja 对象执行 SDK-003 裁剪规则（按本配置启用的协议放宽对应插件对象）；
2. 以 `examples/sdk_mobile_capabilities` 独立消费工程通过 `find_package(Falcon CONFIG REQUIRED)` 只链接 `Falcon::download`，校验生成链接闭包不含 Qt、Daemon、Desktop、connects、drives、task_files、libssh2、libtorrent、libsmb2；
3. 运行能力探针，断言 `create_download_engine()->get_supported_protocols()` 与构建选项一致；对 8 个固定 URL 校验 `is_url_supported()`，禁用协议必须经 `add_task()` 抛出 `UnsupportedProtocolException("... No handler for URL ...")`；
4. 记录安装 SDK 库与消费程序字节数，写入 `docs/performance/mob010-protocol-configs.json`。

## 3. 本机实测

Windows MSVC 19.51 / Ninja Release，2026-12-29：

| 配置 | 协议 | SDK 对象数（download/protocols/core/scheduler） | `falcon_protocols.lib` | 消费程序 |
|---|---|---|---|---|
| `mob-lite` | `http` | 1 / 13 / 25 / 1 | 10,763,070 B | 643,584 B |
| `mob-extended` | `ftp,http,metalink,webdav` | 1 / 14 / 25 / 1 | 12,425,374 B | 796,672 B |

扩展配置额外链接 `falcon_plugin_ftp.lib`（1,099,772 B）、`falcon_plugin_webdav.lib`（1,227,324 B）、`libmetalink.lib`（219,892 B）与 `expat::expat`；两组消费链接闭包均无 Qt/Daemon/设备互联/任务文件依赖。

验证：脚本自测 allow 3/3、forbid 3/3；预设检查 clean；两组能力探针各完成 8 个 URL 校验与禁用协议异常断言；报告检查 clean；新增 3 项 CTest（`MOB-010.*`）。

诚实边界：上述为宿主 Windows x86_64 构建代理验证，Android NDK、Xcode 与 HarmonyOS 交叉编译及真机运行仍为 MOB-011/012/013 的未验证项；产物大小包含调试符号关闭后的静态库，不代表移动平台最终包体积。
