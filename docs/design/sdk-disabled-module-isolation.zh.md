# 禁用模块的零活动验证（SDK-006）

目标：禁用模块后，其连接、监听、后台线程与缓存写入均为零。验证拆成静态与运行时两层，避免只凭编译通过宣称运行时隔离。

## 1. 静态层（无代码可执行）

`scripts/verify_sdk_disabled_modules.py` 复用 `verify_sdk_build_trimming.py` 的解析逻辑，检查：

* 构建选项与 `FALCON_ENABLE_HTTP` 守卫存在；
* 最小 SDK 静态库（download/protocols/core/scheduler）的 Ninja 对象列表中不含未选协议、媒体、缓存、设备互联、daemon、desktop 对象；
* 独立消费工程的真实链接行不含 Qt、Daemon、RPC、connects、libssh2、libtorrent、libsmb2、expat、SQLite。

未编译进产物的模块不存在可发起连接/监听、创建线程或写缓存的代码路径。

## 2. 运行时层（可观测计数器）

`libs/core/tests/unit/disabled_module_isolation_test.cpp` 在禁用 SQLite/P2P/媒体并以实例策略禁用协议的情况下：

* 校验 `validate_instance_config()` 对启用未编译能力的配置返回错误；
* 衡量能力策略构造与查询前后的进程线程数，要求增量 `<= 0`；
* 安装计数型 `ITaskCheckpointSink` 与 `DownloadOutputFactory`，对 6 个禁用 URL 尝试 `add_task()`，全部被 `CapabilityDeniedException` 拦截（发生在处理器解析之前），并在 `drain_for_shutdown()` 后复核计数；
* 设置 `FALCON_SDK006_REPORT` 时输出 JSON 报告：`connection_attempts`、`listen_attempts`、`background_threads`、`cache_writes`、`output_factory_calls` 均为 0，`denied_tasks=6`。

`SDK-006.DisabledModuleReportClean` 校验该报告，CTest 通过 `DEPENDS` 保证执行顺序。

## 3. 诚实边界

运行时的 `connection_attempts`/`listen_attempts` 由「禁用协议在任务准入阶段即被拒绝、且最小构建未编入监听/守护模块」共同保证，并非通用 socket 系统调用拦截器；若宿主自行注册并启用网络处理器，则不属于禁用模块范围。

## 4. 验证记录（2026-12-29）

* 脚本自测：allow 1/1，forbid 7/7；
* 实测报告：`{"connection_attempts":0,"listen_attempts":0,"background_threads":0,"cache_writes":0,"output_factory_calls":0,"denied_tasks":6}`；
* 新增 4 项 CTest，`falcon_core_tests` 492/492；SDK/MOB/PLUGCAT/UI-RD 守卫与新增单测共 31/31 通过。
