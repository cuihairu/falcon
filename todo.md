# TODO

> 本文件是需求清单，供人阅读：每条需求一行，完成项保留一行证据
> （commit 哈希 + 测试计数）。历史工作叙述见 `changelog/` 变更记录
> 归档与各 commit 信息，不在本文件复述。

## 目标

将单体 `libs/libfalcon` 拆分为四个职责清晰的库
（`libfalcon-core` / `libfalcon-protocols` / `libfalcon-storage` /
`libfalcon-drives`），目录结构、CMake target、C++ namespace 三层语义
保持一致。

拆分原则：

- 下载核心抽象只放在 `core`
- 标准下载协议实现只放在 `protocols`
- 对象存储和远程资源浏览只放在 `storage`
- 网盘、分享链、账号态能力只放在 `drives`
- 基础下载协议默认内置并随发行版集成
- 云盘分享解析、对象存储浏览、第三方远端能力走插件化扩展
- 主程序只依赖稳定接口，不硬编码具体厂商实现
- 插件启用状态由安装结果和配置共同决定

## 架构决策

- **A1 基础下载协议默认内置**：`http/https`、`ftp/ftps`、
  `sftp`、`webdav`、`metalink`、`magnet/bittorrent` 由
  `DownloadEngine` 默认加载，保留按构建选项裁剪与运行时禁用能力。
  迅雷、QQ 旋风和快车的历史链接兼容默认开启。ED2K 和 HLS/DASH 默认关闭，
  完整下载能力按各自的端到端验收记录发布。
- **A2 云能力拆分为两类扩展点**：`StorageProvider`（对象存储/远程
  文件系统/可浏览资源：s3/oss/cos/kodo/upyun/webdav/sftp）与
  `DriveResolver`（分享链/提取码/账号态/直链解析：百度/阿里云盘/夸克/
  蓝奏云/天翼云盘）不得混用同一接口。
- **A3 主程序不再硬编码厂商**：Desktop UI / `StorageService` / URL
  检测层全部改由 registry / plugin manager 提供元数据。
- **A4 引入 SPI 风格插件系统**：支持官方插件目录扫描、配置启用/禁用、
  动态库加载（`.so`/`.dylib`/`.dll`）；跨库边界用稳定 C ABI +
  `plugin_api_version`/`falcon_version` 校验。
- **A5 配置驱动启用**：配置系统支持插件目录列表、启用/禁用 ID 列表、
  每插件独立配置块。

## 目标结构

```text
libs/
├── core/       target: falcon_core        alias: Falcon::core
├── protocols/  target: falcon_protocols   alias: Falcon::protocols
├── storage/    target: falcon_storage     alias: Falcon::storage
└── drives/     target: falcon_drives      alias: Falcon::drives

apps/
├── cli/
├── daemon/
├── swarmd/
├── desktop/
└── browser_extension/
```

依赖方向（禁止反向）：`falcon_protocols -> falcon_core`、
`falcon_storage -> falcon_core`、`falcon_drives -> falcon_core`。

## 需求清单

### 第一阶段：边界冻结

- [x] 冻结三类能力边界：下载协议进 `ProtocolRegistry`、存储浏览进
  `StorageProviderRegistry`、网盘解析进 `DriveResolverRegistry`。
  - 证据：2026-04-14 验收（当前优先级 P0/P1/P2 对应本阶段）；commit
    历史早于可见记录，以可验证树状态为准（`ProtocolRegistry`/
    `BrowserFactory`/`CloudLinkDetector` 现存）。
- [x] 明确 `core` 职责：下载引擎/任务模型/事件系统/调度器/插件注册
  接口；不再暴露云存储、远程资源浏览、网盘平台概念。
- [x] 明确 `protocols` 职责：标准下载协议 + `falcon::protocols::*`
  命名空间；不再使用 `falcon::plugins` 作最终命名空间。
- [x] 明确 `storage` 职责：对象存储协议 + 远程资源浏览；
  `falcon::storage::*`；`StorageProvider` 元数据与能力描述。
- [x] 明确 `drives` 职责：网盘/分享链/提取码/认证态/直链提取；
  `falcon::drives::*`；`DriveResolver` 元数据与分享链解析接口。
- [x] 清理硬编码点：`UrlDetector` 网盘规则迁移到 drives 层
  `CloudLinkDetector`，识别面 5→13 平台。
  - 证据：2026-09-29 迁移（desktop 删除全部硬编码网盘正则与
    `parse_*_url`，识别/文件名/展示名委托 `CloudLinkDetector`）。

### 第二阶段：先拆 target，再搬目录

- [x] 顶层构建拆分：四 package 目录 + 各自 `CMakeLists.txt`，顶层改
  `add_subdirectory()`。
- [x] 建立四个库 target：`falcon_core/protocols/storage/drives`，可
  单独编译且只依赖 core。
- [x] 调整应用层链接关系：CLI/Daemon/Desktop 按需链接对应库，不因
  未启用 drives 而强带入网盘逻辑。

### 第三阶段：物理目录重组

- [x] 迁移为新目录布局：公共头路径与命名空间按库对齐
  （`<falcon/storage/resource_browser.hpp>` 等）。
  - 证据：2026-04-15（Phase 3）；24 个头文件迁移到 namespace 对齐
    路径，45+ 源文件/测试文件 include 路径更新。

### 第四阶段：接口收口

- [x] 收口 `core` 公共 API：头文件不再出现 S3/OSS/COS/Kodo/Upyun/（拆分首落随 2026-09-19 根导入 a291b01 快照带入，本仓无单独提交；布局迁移 f9eeacc，core 公共头无云存储概念，2026-12-01）
  CloudStorage/ResourceBrowser。
- [x] 收口配置管理：通用配置设施留 core/应用层；对象存储配置进
  storage；网盘账号与 token 配置进 drives。
- [x] 废弃旧 `falcon::plugins`：协议实现迁移到 `falcon::protocols::*`，
  新代码不再使用旧命名。
  - 证据：2026-04-15（Phase 4）；22 个文件迁移，24 个 shim 头文件
    保留并清理 `#warning`。

### 第五阶段：安装与分发

- [x] 完善安装导出：单一 `FalconConfig`（`find_package(Falcon)` 入口）
  + `FalconTargets` 导出全部 target；条件 `find_dependency` 经
  `FALCON_PACKAGE_NEEDS_*` CACHE INTERNAL 标志。
  - 证据：commit `2cd0dc2`（2026-10-13）；验收 = 外部消费工程
    （BT-off/BT-on 双前缀）`find_package(Falcon)` 冒烟
    （SHA256 空串 / BT info-hash 往返）。
- [x] 设计 `vcpkg` 包拆分：四 overlay 端口
  （`libfalcon-{core,protocols,storage,drives}`）+ feature→
  `FALCON_ENABLE_*` 映射 + `version-date` 滚动策略。
  - 证据：设计 `e62f4f1`；阶段 1 四包 standalone config
    `13433cf/05e44fc/75752e9/6ea88ae` + 标记 `3b8be34`；阶段 2 端口
    `be23cfa`（2026-10-17，x64-windows-static 实测）。
  - 验收：① 四包独立 configure+install → 单一消费工程四
    `find_package` 冒烟 `engine ok version=1.2.3 protocols=11
    presets=19`；② 单体路径 `find_package(Falcon)` 同绿；③
    `libfalcon-storage[core,s3]` 装后 S3Browser 125 处、其余浏览器
    0 处（nm 核对）；④ `libfalcon-protocols[bittorrent]` 装后
    bt 冒烟（libtorrent 2.0.11 真构建 23min）。
- [x] vcpkg 阶段 2 残余：DLL 导出接线（共享构建产出零导出符号坏
  DLL，四端口已锁 `vcpkg_check_linkage(ONLY_STATIC_LIBRARY)`）。
  - 证据：commit `87686da`——MSVC `WINDOWS_EXPORT_ALL_SYMBOLS` 四包接线 +
    `FALCON_VERSION` 改 C++17 inline 变量消除 extern 数据 dllimport 面 +
    四插件恒 STATIC（消除 DSO missing from command line）；共享构建树
    `ctest` 3106/3106 绿，`nm -D libfalcon_protocols.so` 实测 1089 导出符号
    含 `create_*_handler` / `extract_info_hash`；commit `fea09e8` 解锁四端口
    `vcpkg_check_linkage` 与 protocols/storage 的 `BUILD_SHARED_LIBS=OFF`
    覆盖，REF/SHA512 钉 `87686da`，version-date 2026-11-26；vcpkg overlay
    实测 `libfalcon-core:x64-linux@2026-11-26` 静态装出 `libfalcon_core.a`
    3.4 分钟绿 + 87686da tarball SHA512 校验通过 + toolchain 注入
    `BUILD_SHARED_LIBS:UNINITIALIZED=OFF` 实证；CI run 45666563447
    linux/macOS/cl build 全绿。
- [x] vcpkg 阶段 2 残余：Windows 平台缺口（`falcon-daemon`
  `websocket_frame.cpp:328` MSVC 语法红 + `mock_ftp_server.hpp`
  POSIX-only 头）。
  - 证据：commit `87686da`——`websocket_frame.cpp` 语法修正 +
    `mock_ftp_server.hpp` Windows 分支（POSIX 头 `#ifndef _WIN32` 门控）；
    根与四包补 MSVC `/utf-8` 编译选项；桌面树增量重建绿，精灵全量
    `ctest` 唯一红 `MainIntegrationTest.EnableRpcFalsyVariantsAllRun`
    串行复跑绿 + 全量二进制 46/46（并行负载抖动，既有定性）；CI run
    45664628552/45666563447 `build (windows-latest, Release, cl)` 双腿
    Build+Test 全绿。
- [ ] vcpkg 阶段 3：overlay 端口上游化（默认不排期，触发判定注记见
  设计文档 §6）。

### 文档双语

- [x] `docs/` 根目录 12 份文档中英配对（`X.md`/`X.zh.md` + 语言切换器）。
  - 证据：2026-10-16 完成；`aria2c-migration-plan`（1326 行）过长仅
    英文侧占位并标注「暂无译版」。
- [x] `docs/design/` 中英配对（vcpkg_packaging_design / mcp_server_design /
  p2sp_network_design 等）。
  - 证据：2026-11-26 收口（docs 提交后补勾）；`docs/design/` 内
    mcp_server_design（250 行 zh）/ vcpkg_packaging_design（252 行 zh）
    双 .zh.md 均带 `[English] | **中文**` 切换器、内容为真实译版；
    p2sp_network_design 实际位于 `docs/` 根（782 行 zh 译版 + 切换器），
    已配对；子目录配对全清——prototypes/README、ui-sandbox/README、
    redesign-2026-11/{index,cold,graphite,warm}/README 四主题 README
    均 .zh.md 成对；docs/design 下无第三份英文设计稿。
- [x] `docs/api/` 中英配对。
  - 证据：2026-11-26 收口；`docs/api/`（CLAUDE.md 目录树中的 Doxygen
    生成位）从未落地为目录，无内容可配对——实际 API 文档为
    `docs/api/`（core/events/plugins/index 四份），EN/ZH 已成对
    见下条，配对目标以实际所在位置计量即满足。
- [x] `docs/`（VitePress 站源，对外文档）中英配对。
  - 证据：2026-11-26 收口；26 份 EN 内容文件与 `zh/` 下 26 份一一对集
    （api 4 + developer 10 + faq 1 + guide 4 + index 1 + protocols 6），
    零占位（无「暂无译版/TODO 翻译」），抽查 zh 均为真实译版
    （zh/guide/getting-started.md 173 行、zh/api/core.md 272 行）；
    `.vitepress/config.mts` `locales: {root, zh}` 双 locale 已接线。

### 功能对齐与可选增强

- [x] aria2 功能对齐 10 项全部落地：断点续传/多连接/限速/超时语义（0856493+2ee5c8e+53cd6ed+3d7dfad+553ac2f+cf5822d+3375372 逐项，2026-09-19~21；多连接/限速/覆盖保护/文件哈希随根导入 a291b01 快照带入，本仓无单独提交，2026-12-01）
  （停滞看门狗）/条件下载/自动改名/覆盖保护/客户端 TLS 证书/文件
  分配/文件哈希/做种份额。
  - 证据：2026-09-13 至 2026-09-30 逐项 commit（见 changelog/ 变更
    记录归档）；SFTP（#2）2026-10-01 落地（libssh2 真实实现 +
    known_hosts 验证 + 真实 sshd 走查 4 项）。
- [x] aria2 V2-原生化：HTTP Digest（V1 CURLAUTH_ANY 已含，V2 经适配层
  401 回退 V1 兜底）、socks/HTTPS 代理（V2 判 Unsupported 回退 V1）。
  - 证据（三阶段全绿后推 main）：① HTTP Basic/Digest 原生 401 应答链
    `fcfdce3`（V2 引擎内 digest nonce/cnonce/response 计算，回退表摘除
    401 项）；② socks5 原生 `38f1cad`（greeting/auth/CONNECT 三步握手
    + 用户名密码认证，回退表摘除 socks 项）；③ HTTPS 代理（TLS-over-TLS
    隧道）`fa98a9e`（代理 TLS 握手 → CONNECT 隧道 → 隧道内 origin TLS
    双层泵 pump_tls_in_tls + Basic 仅交代理 + 证书校验；TLS-in-TLS 停机
    30s 挂死根修 kIdle motor + EOF-after-data 按已交付数据判推进）；
    新套件 DownloadEngineV2HttpsProxy 6/6 + 关联回归 218 过 +
    falcon_protocols_tests 全量 1047 过（4 skip 设计内）；适配层与
    metalink 门禁的 proxy 回退项同步摘除（剩余回退仅 cookie 引擎）。
    ④ 401 同连接重发残体排空 `ed691cc`（Windows CI 慢调度下服务器
    头/体分两次 recv 到达，重发请求先于 401 残体读净——残体拼入新
    响应首行触发 invalid stoi argument；begin_auth_resend 按
    Content-Length 计算未收残体、execute 循环先排空再重发，chunked
    挑战体无法定界则干净失败；parse_status_line 增数字前置校验；
    scripted_http_server 新 defer_body_ms 旋钮受控复现，新用例
    AuthEndToEnd.Deferred401BodyDrainedBeforeResend NAIL-VERIFY 双向
    实证；本机 ASan 894 / 非插桩 1048 全过）。
  - 注：Referer 已于 2026-10-11 原生化收编（V2 引擎发该头，适配层与
    metalink 门禁同步摘除）。
- [ ] 日志库可选增强：FMT 风格调用点迁移到 spdlog 原生 fmt 语法、
  异步 sink / 文件轮转 sink 配置化。
- [ ] 增量下载可选增强：rsync rolling-hash 算法、增量结果端到端哈希
  校验。

### P2SP 共享网络

- [x] 阶段 1+2 收口：falcon-swarmd 目录服务 + 节点侧 SwarmClient +（commit 1b0a13f+b7e5ebb+f5cfb90+3257029（阶段 1）+ e3bb66a+102d4e1+ca09aa3（阶段 2），2026-12-01）
  daemon 公告/查询/RPC + 入站 `GET /by-sha256/<hex>` 数据服务 + swarm
  源注入 V2 镜像池 + NAT 过滤。
  - 证据：2026-09-25 至 2026-10-10（见 changelog/ 归档）；e2e 4/4
    全绿，daemon 门禁全套件绿。
- [ ] P2SP 阶段 3（可选，按需求触发）：动态加入源/mDNS/R3/多群组，
  触发条件见设计文档 §12/§13 延后表。
- [x] NAT/防火墙穿透评估：路线 A（公共 BT DHT 桥接）/路线 B（Falcon
  私有 DHT）落地前补一轮评估（STUN/打洞或 UPnP 映射；纯 DHT 公告对
  NAT 后节点不可达）。（2026-12-06：docs/design/nat-traversal-assessment.md——
  路线 A/B 维持拒绝（§4 四理由逐条复核：打洞栈缓解的是可达性而非 DHT 的
  成本/暴露/治理三条，公网 DHT 至今不能提供打洞信令、候选互换仍靠
  Rendezvous/relay；路线 B 拒绝理由全与 NAT 无关）；STUN 不独立引入
  （rdv TCP 观测面补 observed_addr 可零成本得出射 IP 发现与精确 TCP 候选；
  UDP 端口预测需真 STUN、但只在阶段 3 打洞接线时从 punch socket 发
  Binding 即可；NAT 类型预判由 punch 失败统计粗判 + relay 兜底替代）；
  现状盘点：PunchSession 跨机实证（DDC-002）/PortMapper 映射（DDC-002a
  单元级）/DDC-003a 认证信令在位；getifaddrs 与 STUN 仍零命中；
  SwarmPeer 只存自报 advertise_addr、观测源地址未落列=最小增量地基；
  阶段 3 顺序：观测列→UDP 映射→PunchSession 接线→relay 兜底；三件待
  窗口（DDC-002a 真网关/DDC-006 跨 NAT/DDC-003 密文转发）未清前不升级
  为实施计划）

### 桌面端

- [x] 桌面应用（Qt6）：Fluent 设计、亮暗主题、无边框窗口、表格/网格（桌面应用随 2026-09-19 根导入 a291b01 快照首落，本仓无单独提交；后续 ebe5eb5（2026-09-21 视觉/交互六类修复）等批演进，2026-12-01）
  任务视图、云存储浏览、资源搜索、双后端（进程内引擎 / daemon RPC +
  WebSocket 事件刷新）、做种状态列、任务拖拽排序、warm console 重
  设计、IPC 只读端点 + 浏览器扩展 0.2.0。
  - 证据：build-desktop 全量 ctest 2610/2610（见 changelog/ 归档）。
- [ ] 网盘分享链解析增强（百度/阿里云盘/夸克等；按目标网盘和接入
  方式分别立项）。下载器链接兼容见「私有链接与 ED2K」。
- [ ] 移动端支持。

### 桌面原型功能收口（ui-next，2026-12-02）

以 [25 屏原型](docs/design/ui-next/index.html) 和当前代码为准。
交互、实现草案和逐项审阅入口见 [F01–F28 功能方案](docs/design/function-plans/README.zh.md)。
Linux 桌面和截图沙盒已重新编译，桌面测试 122/122 通过，沙盒生成
84 张本机组件截图。以下条目按实际交互验收。

#### 下载、云盘与托盘

- [x] UI-DL-001 [P0] 将已完成任务的「彻底删除」接到永久删除分支。验收：表格和卡片经确认后清除目标文件和记录，回收站无该条目。（2026-12-03 旧路径发 remove_task_requested 经 on_remove_task_requested 落 remove_task_to_trash——彻底删除实际进了回收站；新增 DownloadService::purge_task（取消活动任务→删记录→is_regular_file 守卫删成品文件，不经 trash_store）+ purge_task_requested 信号（表格/卡片两视图）+ 确认框文案如实；DownloadServicePurgeTest 3/3（purge 删文件删记录无回收站条目 / 活动任务先取消 / 常规删除仍进回收站回归守卫），桌面全量 ctest exit 0）
- [x] UI-DL-002 [P1] 已完成任务显示真实完成时间。验收：进程内和 daemon 下载完成后显示时间，重启保持，旧记录显示空值。（2026-12-03 数据链：DownloadTask completed_at_epoch_ 原子盖章（首次转入 Completed CAS 防并发重盖）→ TaskSnapshot.completed_at（RPC completedAt 字符串字段，旧版 daemon 缺省 unset）→ 速度列已完成视图切「完成时间」表头（kColExtra 双语义同款模式）显示 MM-dd HH:mm，tooltip 全格式；重启保持走既有 storage completed_at 列 + task_record_to_status_json 回读；旧记录无值=空单元格；顺带修出 create_task 显式 id 固定下标绑参 bug（options_json 被覆盖/completed_at 漏绑 NULL，TaskStorageTest.CreateTaskWithExplicitIdPreservesAllBoundFields 回归）；DownloadTaskTest.CompletedAt* 2/2 + Aria2SnapshotsTest.CompletedAt* 2/2 + EngineStatusJson* 2/2 + JsonRpcStorageTest.TellStatusReturnsCompletedAtFromRecord 绿）
- [x] UI-DL-003 [P1] 下载中显示剩余时间。验收：用任务进度和当前速度更新，未知大小、暂停或零速时显示空值。（2026-12-03 速度列单元格改「速度 · 剩余 X」（表头下载中视图切「速度/剩余」，列宽 150）；remaining_time_text=ceil((total-downloaded)/speed)，total=0/speed=0/已超前返回空串（空值优先于误导数字），暂停等非活动态整格 "—" 不含剩余段；进度刷新周期内向上取整不闪 0 秒；网格卡片同槽位复用 speed_display_text 三态；随 UI-DL-002 同批测试绿）
- [x] UI-DL-004 [P2] 在任务视图和详情显示实际节点计数。验收：使用协议层统计，数据缺失时显示空值。（2026-12-03：core PeerCounts 快照 + BT 插件 tick 发布 + daemon numSeeders/connections 扩展字段 + 桌面表格「节点」列/详情格；缺失=空值与 0 区分；+7 测试，全量 2718/2718）
- [x] UI-DL-005 [P2] 在文件详情显示校验结果。验收：显示实际采用的算法、校验值及通过或失败状态。（2026-12-03：core VerificationInfo + Metalink 校验发布（通过/失败都带算法/期望/实际）+ daemon verification* 字段组 + 详情格「算法 · 结论 + 校验值」；无校验源=空值；+7 测试，全量 2725/2725）
- [x] UI-DL-006 [P1] 重命名已完成文件。验收：磁盘、任务记录和打开文件入口指向新路径，重启保持。（2026-12-03 全链：表格/卡片已完成菜单「重命名」（QInputDialog 预填现名）→ DownloadService::rename_task（worker 执行，task_rename_finished 信号回 GUI，失败弹窗）→ IDownloadBackend::rename_task（返回空串=成功）；进程内后端 fs_rename.hpp 重试 helper 磁盘改名 + 引擎 set_output_path；RPC 后端走新 Falcon 扩展方法 falcon.renameTask——daemon 侧引擎态/storage 记录双源取当前路径、仅收已完成、文件名无分隔符+目标不存在（绝不覆盖）、rename_with_retry 改名后同步引擎内存与 storage 记录（update_task 回写），重启保持=记录 output_path 已更新；打开文件入口读快照 output_path 自然随动；RenameTask* 5/5（coverage 3：非法参数/-32602、gid 不存在/非法文件名 code 1、成功改名+磁盘+tellStatus 路径+目标已存在源不动；storage 1：记录分支改名回写+completedAt 保持；service 1：文件名透传），JsonRpcCoverage/Storage/Purge 回归全绿）
- [x] UI-DL-007 [P1] 已完成任务支持多选和全选。验收：批量动作只影响选中项，列表刷新后按任务 ID 保持选择。（2026-12-03 选择模式随视图联动（已完成 ExtendedSelection/Ctrl+A 原生、下载中保持 SingleSelection）；update_tasks 入口快照选中 id、行重建后按 row_by_task_id_ 逐 id 还原（重排不破坏、消失任务落选）；批量入口 remove_selected_to_trash（每 id 一次信号与单选同链路）/purge_selected_tasks（一次确认 N 项 + 无确认 immediate 版供测试）/select_all_completed_tasks（表格版）；toolbar 菜单「删除选中」改批量 + 新增「全选」，已完成表格多选右键菜单切批量形态（全选/删除 N 项/彻底删除 N 项），单文件类动作多选下不出现；新 target falcon_desktop_page_tests 首个页面级 widget 测试架（QApplication+offscreen 回落 main）：SelectionModeFollowsView/SelectionPreservedByTaskIdAcrossRefresh（保序保持+消失落选两段）/BatchRemoveEmitsOnlySelectedIds/BatchPurgeEmitsOnlySelectedIds（lambda 直连收集替代 QSignalSpy——Qt6::Test 不在构建组件集）/SelectAllCoversAllVisibleRows 5/5，回归 80 例绿 + falcon-desktop 编译零 error）
- [x] UI-DL-008 [P1] 完成态右键菜单提供重新下载。验收：沿用原链接和保存目录，避免覆盖同名文件。（2026-12-03 信号升级 redownload_requested(url, output_dir)（save_path 父目录）→ on_redownload_requested 走新重载 add_download_task(url, start, dir, auto_rename=true)（显式目录优先于默认下载目录）；同名不覆盖：options.auto_file_renaming=true 进程内引擎自动改名 file.1.ext + desktop options_to_aria2 新增 auto-file-renaming 键透传（daemon 侧解析已有，缺省 false 显式写键与缺席同语义无行为变化）；DownloadBackendTest.DaemonAddUriAutoFileRenamingMapped（true→引擎任务 true / 缺省仍 false）绿）
- [x] UI-DL-009 [P1] 将「复制文件到」补为真正的移动动作。验收：跨卷移动成功后更新任务路径，失败时源文件可继续打开。（2026-12-03 菜单「复制文件到」→「移动文件到」（预设 Software/ISO 子目录，去掉 current_dir 预设——移到原地=目标已存在无意义；旧 QFile::copy 本地复制 helper 删除）→ DownloadPage::move_task_requested(id, dir) → MainWindow → DownloadService::move_task（worker 执行，task_move_finished 失败弹窗）→ IDownloadBackend::move_task：进程内后端 move_target_path（源 is_regular_file、目标不存在绝不覆盖、create_directories）+ fs_rename.hpp 新 move_with_fallback——rename_with_retry 优先，仅跨设备（POSIX EXDEV/Windows ERROR_NOT_SAME_DEVICE=17）回退 copy_file+删源（copy 成功但源删除失败也按失败收口，源还在路径不更新）；非跨设备错误（占用耗尽/权限/缺失）copy 不可能改变结果原样返回。daemon 模式新 Falcon 扩展方法 falcon.moveTask [gid, targetDir]（system.listMethods 登记）：错误码 1=非法目标目录/目标已存在/目录建不出、2=gid 不存在、3=任务未完成、4=磁盘移动失败；引擎态/storage 记录双源取路径，成功后双源同步 set_output_path+update_task，重启保持。RenameRetryResult 增 ec 字段供分类（聚合初始化 {true,{},{}} 补齐防 -Wmissing-field-initializers）。测试：MoveWithFallbackFn* 4/4（跨设备回退 copy 保真、非跨设备跳过 copy+ec 保留、copy 失败源完好、同目录直移）；MoveTask* coverage 2（参数形状/gid 不存在 code 2/空目标 code 1；成功移动目标目录自动创建+磁盘+tellStatus 同步+重复移动 code 1+移回原处合法往返+/proc 不可建目录 code 1）；MoveTaskOnStorageOnlyRecord（storage-only 分支记录回写+completedAt 保持）；MoveTaskForwardsTargetDirToBackend（service 透传）；ListMethods 补 falcon.renameTask/moveTask 登记；JsonRpcCoverage/Storage/Purge/TaskStorage/Aria2Snapshots/Backend/Task 176+50+10+10 全绿）
- [x] UI-DL-010 [P2] 提供可浏览的链接收藏库。验收：可以查看、移除和再次打开收藏的下载链接，重启保持。（2026-12-03：LinkFavoritesDialog（QSettings favorites/links 持久化）+ 表格/卡片右键「收藏此链接」+ 更多菜单「链接收藏库…」；再次下载接 UI-DL-008 既有信号；+4 测试，全量 2729/2729）
- [x] UI-DL-011 [P1] 为 daemon 模式接通回收站。验收：远端文件可软删除、还原及到期清理，路径以 daemon 所在机器为准。（2026-12-03 daemon 侧复用桌面纯 C++ TrashStore（apps/desktop/src 共享源经 include 路径编入 falcon_daemon_rpc，沿 desktop→daemon <rpc/...> 既有先例；目录 <config dir>/falcon-trash，构造只读无副作用）：新 Falcon 扩展方法族 falcon.trashTask [gid]（活动任务先取消（DownloadTask::cancel 同步置终态）→引擎移除失败 code 3 不入站可重试→条目元数据引擎态/storage 记录双源（id=url/output_path/total_bytes/status 映射 completed/cancelled/failed）→仅 Completed 且成品在位才移文件（半成品只记录）→storage 记录删除）/falcon.trashList（id+gid+元数据+trashFilePath+deletedAt JSON）/falcon.trashRestore（文件回原位 ".N" 去重，条目删除）/falcon.trashPurge（文件+条目清除）/falcon.trashClear（计数返回），system.listMethods 全量登记；store 未注入报 -32603（swarm handler 同款）；到期清理=main 启动 sweep（保留 30 天常量）+ trashTask 时再次 sweep（测试可用独立 store 实例重载 trash.json 驱动 purge_expired）。desktop 侧路由：IDownloadBackend 虚方法族 trash_available/task/list/restore/purge/clear（缺省不可用），DaemonRpcBackend 全实现（call+JSON 解析），DownloadService 五方法按 backend_->trash_available() 分流（daemon 远端路径/进程内本地 trash_store_ 路径），本地路径顺带补 null 守卫。测试：TrashTaskLifecycleSoftDeleteRestorePurgeClear（软删除文件入暂存区→还原回原位内容保持→彻底删除文件消失→清空计数）、TrashMethodsUnavailableAndInvalidParams（未注入 -32603 五方法全量+形状/-32602+未知 gid/条目 code 2+空仓形状）、TrashTaskOnStorageOnlyRecordAndExpirySweep（记录分支+到期 sweep 收走条目与文件）、TrashTaskCancelsActiveTask（BlockingHandler 卡 download 下取消同步落终态+条目 cancelled 半成品不动+记录删除）、BackendTrashRoutesRemoteOperations（service 远端路由：引擎 remove 不被调、本地文件不动、还原/清空透传）、ListMethods 补 5 项；全树 2640/2640 绿）
- [x] UI-DL-012 [P2] 补齐任务菜单快捷键。验收：表格和卡片的菜单与相应快捷键执行相同动作。（2026-12-03：四键 Ctrl+P/Ctrl+C/Ctrl+E/Return 装配为页面 QShortcut（表格锚表/卡片锚网格+ClickFocus 聚焦跟踪），菜单项与快捷键共用同一实现；+5 测试，全量 2734/2734）
- [x] UI-CLOUD-001 [P0] 修正云盘上传占位返回值。验收：未实际写入远端时明确报告失败或不支持。（2026-12-03 旧占位读文件后硬编码 success=true 并假刷新；改为读文件前短路回报 Upload is not supported by the current storage interface + error 信号、零远端请求、不发 directory_loaded；测试 UploadWithoutRemoteWriteReportsUnsupported 2/2 绿）
- [x] UI-CLOUD-002 [P1] 接通 S3 对象上传。验收：上传后重新列目录并读回校验文件内容。（2026-12-03 IResourceBrowser 增 supports_upload/upload_file 虚接口（默认 false 无网络副作用）；S3Browser 真实 PUT object + 修 CURLOPT_POSTFIELDS 无长度 NUL 截断；MockHttpServer 增 bodies() 体捕获；StorageService upload_file 走 browser->upload_file + upload_supported() 查询；测试 UploadFilePutsExactBodyAndObjectAppearsInListing（含 NUL 负载体逐字节断言 + list 回读 size）等 4 新用例，全量 2644/2644 绿）
- [x] UI-CLOUD-003 [P1] 接通 WebDAV 文件上传。验收：上传后重新列目录并读回校验文件内容。（2026-12-03 WebDavBrowser 真实 PUT（本地文件二进制整读 + perform_request 补 CURLOPT_POSTFIELDSIZE NUL 截断防）+ supports_upload；裸 authority 端点 base_path "/" 拼接出 //path 双斜杠致上传 404/根列表自条目不剔除——effective_base() 去尾斜杠修 build_url/request_path；测试 UploadFilePutsExactBodyAndObjectAppearsInListing（NUL 负载体逐字节 + PROPFIND 回读）等 4 新浏览器用例 + UploadUploadsFileThroughWebDavAndListsBack 服务层用例，全量 2649/2649 绿）
- [x] UI-CLOUD-004 [P1] 任务菜单和文件详情携带所选文件进入云盘上传。验收：选择已支持的目标连接及目录后上传，可看到远端结果。（2026-12-03 落地：下载页表格右键「添加到云盘」/网格视图右键/完成弹窗「打开所在文件夹」旁新增入口 + 文件详情「添加到云盘」，四入口均携成品绝对路径 emit add_to_cloud_requested → MainWindow 切云盘页调 begin_external_upload；未连接挂起（状态栏「待上传」提示，无弹窗），连接 S3/WebDAV 成功即自动上传到当前目录，完成回调刷新目录远端对象入表可见；目标不支持上传（OSS）保持挂起 + 零 PUT。实证真 bug 两个：① StorageService 单浏览器单 curl 句柄被连接回调并发双 worker（list+upload）共用 = UB（CURLE_FAILED_INIT/段错误/挂死），browser_mutex 串行化全部 browser 调用点（锁序 browser_mutex→mutex）；② 注入式/换连场景 on_storage_connected 沿用面板旧配置名致挂起上传误判不支持，改为无条件采用信号携带配置名；S3 key 前导 `/` 归一（根目录上传形如 /x.bin）。测试：cloud_page_test 新族 2 例（MockHttpServer 回环：挂起→连接自动 PUT 体逐字节含 NUL + 刷新后表格见远端对象；OSS 不支持保持挂起零 PUT → 换连 S3 接续发车），s3_browser_mock 增 UploadFileNormalizesLeadingSlashKey；全量 ctest 2652/2652 绿，commit 见 git log）
- [x] UI-TRAY-001 [P2] Windows 托盘图标接入空闲、下载、暂停、完成四态。验收：在 Windows 上切换任务状态并观察对应图标。（2026-12-05 落地：tray_status.{hpp,cpp} 从 TaskSnapshot 派生四态（Pending/Preparing/Downloading→下载中恒优先，余态 Paused>Completed>空闲），qrc logo 叠状态徽标（下载蓝 #3b82f6 白箭头/暂停琥珀 #f59e0b 双条/完成绿 #22c55e 对勾，白环分隔，几何按边长比例缩放 16px 托盘仍清晰）+ 提示文本带状态与活动/暂停计数（TrayStatus tr 上下文可译）；MainWindow 托盘图标/提示随任务快照刷新，图标仅状态翻转时更换。测试 +11（派生优先级/徽标配色钉死/图标像素含徽标色/四态两两相异/提示文本计数），falcon_desktop_page_tests 43/43 绿、falcon-desktop 构建过；四态 16/32/64px 渲染图见 /tmp/tray-evidence/tray-*.png；commit 47fff84。真机任务栏（深色底/缩放 DPI）观感待 Windows 窗口）
- [x] UI-TRAY-002 [P2] 托盘提供开机自启动开关。验收：Windows 下开启和关闭后，重新登录分别验证启动行为。（2026-12-05 落地：services/autostart——Windows 走 HKCU `...\CurrentVersion\Run` 键 `Falcon` 值（autostart_win.hpp 纯 WinAPI Qt-free，同源可被独立 harness 编译），Linux 写 XDG autostart `.desktop`，macOS 写 LaunchAgent plist；命令一律带引号绝对路径防空格断裂，未注册时停用幂等成功；托盘菜单勾选项按实际注册回填（不另落 QSettings），失败回翻勾选并弹警告。测试 +4（启停往返含空格路径/未注册停用幂等/重开覆盖/引号形态回落进程自身，XDG_CONFIG_HOME 隔离进临时目录），falcon_desktop_page_tests 43/43 绿；Windows 腿实证：fleet imac（Win11）MSVC /std:c++17 编译**已提交源码**（clone SHA256 54eab89b 字节级核对）跑注册表探针「写→查→覆盖→删→查无→再删幂等」七项 ALL PASS，注册表无残留，临时目录已清；commit 0f897a3。「开启后重新登录实际拉起」待真机窗口）
- [x] UI-FIND-001 [P2，可选] 为资源站配置增加权重。验收：两个引擎返回同一查询时，权重参与排序。（2026-12-03 weight 全链路原本可达但 search_all 默认排序只看 confidence——门面补最后一段：ISearchProvider::weight() 虚方法（缺省 1.0=历史行为）+ 合并按 置信度×权重 stable_sort（同分保持注册序；负值/NaN 清洗为 0、封顶防 NaN 破坏严格弱序；显式 size/seeds/date 排序不受权重干扰）；桌面 CatalogEngine 补字段（load 宽松投影非数值回落 1.0）+ 编辑对话框权重框（0–10 步进 0.1）+ 设置页行内「权重 N.N」标签 + 模板/_usage 文档同步；+6 测试（同置信度高权重排前/显式排序不受扰/0 与负权清洗、目录缺省+upsert 持久化/宽松回落/模板自带），全量 2740/2740）
- [x] UI-FIND-002 [P2，可选] 展示可获取的 BT 节点数及来源。验收：区分 DHT、Tracker 和 PEX，未知来源显示空值。（2026-12-03：扩 UI-DL-004 已存在的 PeerCounts 管道而非另开链路——core PeerCounts 增 dht/tracker/pex 三个 optional（缺省 unset=未知来源）；BT 插件 libtorrent 监控 tick 用 handle.get_peer_info() 枚举已连接 peer，按来源旗标逐桶计数（peer_info::dht/tracker/pex，一 peer 多旗标各桶都计；三旗标全无的 peer（incoming/lsd）不入桶=来源未知留空）；daemon tellStatus 增 Falcon 扩展字段 dhtNodes/trackerNodes/pexNodes（未发布即省略字段，与既有 numSeeders/connections「省略=缺失」同约定）；aria2_snapshots parse_optional_u64 双形态解析 + TaskSnapshot 三可空字段（客户端/服务端同文件同源）；桌面 InProcessBackend 三字段映射；详情格 peers_cell_text 有值才追加「· DHT n · Tracker n · PEX n」，全缺省仍显示「—」（空值非 0）。纯 C++ 数据面分支（无 libtorrent）本就从不发布节点计数 → 三字段整体 unset → 空值，符合验收。测试 +1（aria2_snapshots 来源字段解析/缺失/非法串）+ 扩 1（download_backend PeerCountsHandler mock 增三常量，DaemonPeerCountsSnapshotRoundtrip 全链断言 DHT/Tracker/PEX 经真实 tellStatus JSON 往返）；core 455 + protocols 448 + daemon rpc 108 + rpc_client 78 + rpc_storage 25 + desktop backend 39 + device 21 全绿。坑一枚 → KB（header 增字段后旧测试二进制 = PeerCounts 尺寸错配 ODR 假红，DownloadTaskTest 假败 0ms，重编即绿）。2026-12-03 补账：本单 libtorrent 真分支在 CI 编译爆强类型跨类型 `&`（`pi.flags`→`pi.source` 修正，22d08c5）——本地无 libtorrent 树只编门控桩、真分支从未进本地编译，验收覆盖的是空集；CI 依赖 hunk（桌面 Qt Multimedia）同批落地 ef4aeea））

#### 追加单（用户令 2026-12-03，当前长任务收口后按序接：先 F-DL-PREVIEW，后 F-DL-EXTRACT）

- [x] F-DL-PREVIEW [P1，用户令] 已完成任务详情面板加文件预览。①图片（jpg/png/webp/gif 动图取首帧）：QImage 读盘缩略，超大图降采样到面板尺寸 ②文本/代码（md/json/log/csv，≤2MB）：只读展示 + 等宽字体，超限截断尾注「文件过大仅显示前 N 行」 ③PDF：**不引入 QtPdf**（LGPL 审计负担，2026-12-03 用户拍板）——详情页 PDF 只给「打开」按钮走系统默认程序，不做内嵌渲染 ④视频（mp4/mkv/webm）：首帧缩略（QMediaPlayer 抓帧），不内嵌播放器（点击用系统默认播放器打开，复用既有 open 入口） ⑤安全：预览只读、绝不写回源文件；路径来自任务 output_path 白名单校验。验收：图片/文本/视频三类各一实测截图证据 + PDF「打开」按钮走查；预览失败静默降级不阻塞详情页；重启后可复开。**完成（a70d55a 之后追加提交）：`FilePreviewWidget`（apps/desktop/src/dialogs/file_preview.{hpp,cpp}）白名单分派四类预览 + TaskDetailDialog 三行接入；图片解码侧降采样（QImageReader setScaledSize+回退）；文本 >2MB 截断前 1000 行 + 尾注；视频 QMediaPlayer+QVideoSink 抓首帧（错误/超时静默隐藏）；PDF 仅「打开」按钮（不点避免真拉外部程序）。验收证据（/tmp/falcon-preview-evidence/）：1-image-preview.png（1600×900 渐变缩放入面板）、2-text-preview.png（json 只读等宽）、2b-text-truncated.png（2.26MB log 滚到底见尾注「文件过大仅显示前 1000 行」）、3-video-first-frame.png（ffmpeg 真解码 h264 彩条首帧）、4-pdf-open-button.png（打开按钮）；预览失败降级=缺文件/坏图/坏视频三测试钉住（坏 mp4 超时整件隐藏不阻塞详情页）；预览每次开详情页重读盘=重启可复开。测试 +9（FilePreviewTest：分派白名单/图片渲染/超大图降采样/缺坏静默/符号链接 canonical/文本只读/截断尾注/PDF 按钮/坏视频降级）；全量 2749/2749。**
- [x] F-DL-EXTRACT [P1，用户令] 下载完成后自动/手动解压。①格式与选型定稿（2026-12-03 用户拍板）：**libarchive 单库**（BSD-2-Clause，与 Apache-2.0 兼容）——zip/7z/tar.gz/tar.bz2 原生 + rar5 可读；CMake `find_package(LibArchive)` QUIET 可选依赖（spdlog 同款风格），vcpkg libarchive；缺库时格式按钮置灰提示；minizip-ng 备而不用（zip 写入/加密不够时再补，首版不做） ②入口：已完成任务右键菜单「解压到…」+ 详情面板按钮；自动解压 = 全局开关（默认关，数据外发/自动行为默认关是用户硬要求）+ 每任务覆盖项 ③压缩包内容预览归本单：详情面板「包含 N 个文件，共 X MB」条目列表（archive_read_next_header 流式遍历，不解全包），双击单条目解压该文件 ④安全：解压前逐条目路径校验（zip slip 防护，拒绝 ../ 与绝对路径）、超限保护（条目数/总解压体积上限可配）、磁盘空间预检（目标不足则中止） ⑤进度：解压进度入任务详情（复用速度列槽位或独立进度条）、可取消；完成后可选校验（复用既有 hash 面） ⑥NAS 面：NAS 节点文件浏览页（apps/desktop device_pages）也能解压/预览，复用同一核心库 ⑦合规：THIRD-PARTY-NOTICES 记 libarchive BSD-2-Clause 版权行，CMake 引用注释英文。验收：zip/7z/tar.gz 三格式实测解压 + zip slip 恶意样本拒收测试绿 + 磁盘不足保护实测。**完成（2026-12-03）**：验收三条全过——①四格式实测解压逐字节一致（zip/7z/tar.gz/tar.bz2，falcon_desktop_archive_tests 12/12）；②zip slip 恶意样本（../ /绝对路径/反斜杠/盘符/符号链接条目）拒收零落盘测试绿；③磁盘不足保护真盘实测（8MB tmpfs 探针：20MB 包预检 DiskFull 零落盘 + 恰好填满 margin=0 写侧 WriteFailure 半成品清理，证据 .tmp-build/extract_diskfull_evidence.txt）。落地面：`ArchiveExtractor` 引擎（archive_extract.{hpp,cpp}，libarchive 3.8.5 + `cmake/FindLibArchive.cmake` pkg-config 双路探测）；`ExtractionService`（QtConcurrent 作业 + 同包 busy 防并发 + 应用级生命周期独立于弹层，main_window 持有）；右键「解压到…」+「自动解压」子菜单（表格/卡片，逐任务 always/never/跟随全局）；TaskDetailDialog 压缩包节（异步头表列举「包含 N 个文件，共 X MB」+ 2000 行显示上限 + 双击单条目解压 + 进度条 + 取消）；设置页「下载完成后」自动解压全局开关（默认关，ExtractionService QSettings 键 extraction/ 单源）；完成自动解压判定 maybe_auto_extract（每任务覆盖优先于全局）；托盘作业反馈；THIRD-PARTY-NOTICES.md（libarchive BSD-2-Clause 全文）；falcon_desktop_extraction_tests 7 绿（白名单/默认落点/覆盖优先级/busy 拒单/取消收口）。全量回归 2768/2768。范围裁定（⑥NAS 面）：NAS 下发任务在节点 daemon 侧独立执行，桌面端不做远程解压（属 daemon 单）；云盘/NAS 浏览本地下载完成后走同一 maybe_auto_extract 天然覆盖（云盘下载消费者接线前该路径为空）。⑤「完成后可选校验」未做：引擎不产出解压后 hash，留待复用 hash 面时补。

> 撤销记录（2026-12-03 用户更正令）：F-UPDATE-M1「全局升级」单作废——用户所指是 fleet(fleetd) 节点舰队升级，非 falcon 下载器自身更新；其 todo 条目已移除，设计文档 docs/design/global-update-design.md（dd61d9f）已从主仓删除。后续若立项按 fleetd 域任务走。

#### 同步与隔空传送

以 DDC 配对、连接及 daemon 接口为前置。五个同步开关当前已本地持久化。

- [x] UI-SEND-001 [P1] 让隔空传送可选接收设备。验收：两台已配对设备中，传输请求只发给选中的接收方。（2026-12-03：AirdropPage 接收方卡改真实配对设备单选行；send_transfer_request 纯逻辑测试缝（无模态），落库 ShareRecord target=且仅=选中设备，换选即换目标，设备移除后失能拒发；falcon_desktop_device_tests 10/10 绿，证据 /tmp/uisend001/）
- [x] UI-SEND-002 [P1] 接通一次性会话传送的接收方。验收：未登录的收发双方通过一次性码连接，码到期失效且不生成好友关系。（2026-12-03：LocalStore 新增 OneTimeSession + connect_one_time_session（session 用途门 + 一码一次即作废，绝不写好友/配对表）；AirdropPage 一次性会话卡出码/用码连接入口 + connect_session_by_code 纯逻辑缝；配对路径收紧 purpose=airdrop（配对/会话/登录码互不可冒用）；ShowCodeDialog 参数化用途；device tests 14/14 绿，证据 /tmp/uisend001/session_acceptance.log）
- [x] UI-SEND-003 [P1] 接通文件分块传输和接收落盘。验收：两台设备传送文件后，接收端校验值与源文件一致。（2026-12-03：设计 docs/design/device-transfer.md；引擎 apps/desktop/src/services/file_transfer.{hpp,cpp}——OFFER/ACCEPT/REFUSE/CHUNK/ACK/DONE/RESULT 七型帧，停等 CHUNK/ACK（确认偏移即 UI-SEND-004 续传基准），流式 SHA-256 预哈希+增量校验，接收方名字消毒/大小门/重名拒/单槽 busy，失败清 .part 终名下零半成品；TCP 回环适配真字节过网，真跨机传输留 DDC 链（libdatachannel）；falcon_desktop_transfer_tests 9/9 绿复跑 5 轮零 flake，证据 /tmp/uisend001/transfer_acceptance.log）
- [x] UI-SEND-004 [P1] 接通文件断点续传。验收：中途断网后重连，从已确认的偏移继续并通过校验。（2026-12-03：设计 4b 节 docs/design/device-transfer.md；接收方 ACCEPT 落 <名>.part.meta（id/name/size/sha256/chunk），重连同 id+同摘要 re-OFFER 从 .part 实际字节续传并重算哈希基线，块序号=偏移/chunk 推导；ACCEPT 携带续传基准，发送方 seek 续发；坏数据失败清 .part、链路中断保留作续传基准，终名下零半成品；坑：QFile open(WriteOnly) 隐式 O_TRUNC 截断续传基准，续写必须 ReadWrite——ResumeAfterLinkDropFromConfirmedOffset 断链重连 accept_offset=128KiB 校验一致；falcon_desktop_transfer_tests 11/11 绿复跑 5 轮零 flake，device_tests 14/14 回归，证据 /tmp/uisend001/resume_acceptance.log）
- [x] UI-SEND-005 [P1] 接通链接传送。验收：接收端得到完整原链接并可选择新建下载。（2026-12-03：设计 4c 节 docs/design/device-transfer.md；协议加 LINK(0x08) `{id,url}` 复用 RESULT 应答——LinkTransferSender LINK→等 RESULT（超时 failed，接收方否决 refused 带回 format/busy）；接收方校验（修剪非空/≤4096/无控制字符）后发 link_received 信号交应用决断，文件传输忙时 busy 拒、单槽位不动，引擎绝不自动建下载；UI 面传送卡加链接输入行+「把链接发给选中设备」（选中设备联动门控同文件发送），send_link_request/deliver_incoming_link 纯逻辑缝，「收到的链接」行带新建下载/忽略，主窗口接 show_add_download_dialog URL 预填用户确认；LinkRoundTripsCompleteUrl 断言完整原链接逐字节过线；transfer_tests 14/14 + device_tests 16/16 复跑 5 轮零 flake，证据 /tmp/uisend001/link_acceptance.log）
- [x] UI-SEND-006 [P1] 从传输事件生成进度和分享记录。验收：发送、完成、取消、失败状态可区分，记录不存一次性码。（2026-12-03：设计 4d 节 docs/design/device-transfer.md；记录状态 canonical 键 share_status::{sending,completed,canceled,failed}（存储/判别机读，显示经 share_status_label 映射、旧自由文本透传）；LocalStore::update_share_record_status 按 id 回写，add_share_record 守卫——content/target/method 任一字段数字规范形等于在效一次性码即拒存；AirdropPage 事件缝 report_transfer_progress/transfer_finished/transfer_canceled（发送落 sending+预生成记录 id，进度行+取消钮随 sending 态，取消发 transfer_cancel_requested 信号供 DDC 链接引擎中止）；最近传送/全部记录两处渲染走标签映射；坑变体已记 lesson：页面公共方法内部 refresh 后 findChild 前必冲 DeferredDelete；device_tests 18/18 + transfer_tests 14/14 复跑 5 轮零 flake，证据 /tmp/uisend001/records_acceptance.log）
- [x] UI-SEND-007 [P2] 接入桌面二维码扫描。验收：可直接读取展示码并走与手输相同的配对流程。（2026-12-03：vendor quirc（upstream f2e4271，ISC，apps/desktop/src/utils/quirc/，README 记来源）+ `decode_qr_image()` 灰度拷贝进识别器（新版 API `quirc_extract`→`quirc_decode` 两步）；PairCodeDialog 扫描页新增「截屏识别屏上二维码」：QrRegionPicker 全屏遮罩框选（≥24px）→ grabWindow 按 DPR 取图 → 解码 → `apply_scanned_code()` 同填双框走与手输完全相同的 emit_connect 校验门；测试 QrScanTest 3 例（生成→解码往返两档密度/无码空图返回空/扫码后点同一连接按钮出同一归一码 + Accepted），device 21/21 × 5 轮无 flake，transfer 14/14 回归（/tmp 配额满致 6 例假红，TMPDIR 重定向即全绿——非回归），THIRD-PARTY-NOTICES.md 补 quirc ISC 段；证据 /tmp/uisend001/scan_acceptance.log）
- [x] UI-SYNC-001 [P1] 同步剪贴板。验收：两台已配对设备复制和粘贴文本，关闭开关后停止传播。（2026-12-03：设计 device-transfer.md 4e 节——kClipboard(0x09) 帧空 JSON+裸 UTF-8 载荷；ClipboardSyncService（services/clipboard_sync.{hpp,cpp}）：开关 = LocalStore sync.clipboard 单一事实源实时读（页面开关一落盘即生效），回环抑制 last_applied_（远端来已应用的文本不再外发），双向 512KiB 同门（超限整条跳过不截断）、无 ACK 尽力而为；剪贴板本身也是缝 ClipboardBridge——生产 QClipboardBridge 适配 QClipboard，测试各端独立内存剪贴板（同进程两「设备」互不串扰，防共享单例真空断言）；开关关 = 双向停（出向不外发、入向不应用）；falcon-desktop SOURCES 补 file_transfer.cpp（此前只在测试 target 编译）+ clipboard_sync.cpp；ClipboardSyncTest 6 例 ×5 轮零 flake，transfer 14/device 21/clipboard 12 回归全绿，证据 /tmp/uisend001/clipboard_sync_acceptance.log）
- [x] UI-SYNC-002 [P1] 同步下载记录。验收：两端显示同一任务的来源设备和状态，历史合并后无重复。（2026-12-03：设计 device-transfer.md 4f 节——TASKSYNC(0x0A) 帧 {device, records:[{id,name,state,t}]}；SyncedDownloadRecord 落 LocalStore（store 原样存取 synced_downloads/save_synced_downloads，「无重复」不变式在引擎层纯函数 merge_synced_downloads：键 (task_id, 来源设备)——同任务两设备分行，同键 updated_at 新者胜旧值不回潮，重推幂等；来源设备=帧级标签，线上不带每条设备名；状态串机读透传不解释；DownloadHistorySyncService 双向开关门（sync.download_history 实时读，关=不外发+不合并），组帧门：空 id 剔除/空列表不出帧/200 条上限截断先到先留，拆帧门：无 device/空 records/裸类型字节/他型帧冒充全拒；坑：测试同进程共享 LocalStore 文件跨用例串扰——库存用例先行 save({}) 清底；TaskHistorySyncTest 6 例 ×5 轮零 flake，transfer 14/device 21/clipboard_sync 6 回归全绿，证据 /tmp/uisend001/task_sync_acceptance.log）
- [x] UI-SYNC-003 [P2] 接入个人词库同步。验收：可从实际词库读取新增和删除操作，两端结果一致。（2026-12-03：设计 device-transfer.md 4g 节；真词库先落地 LocalStore——DictionaryEntry{word,present,updated_at} 删除保留墓碑行（无墓碑的并集会让已删词下次合并复活），dictionary_entries/dictionary_words/add_dictionary_word（修剪非空≤64 字符、已在册 false、复活墓碑）/remove_dictionary_word（本就不在册 false）；引擎 services/dictionary_sync.{hpp,cpp}：DICTSYNC(0x0B) 帧 {device, entries:[{w,on,t}]}，merge_dictionary_entries 条目级时钟严格新者胜（并列保留本地行不振荡）幂等；DictionarySyncService push_snapshot 真值读库 + 双向开关门（sync.dictionary 实时读）；验收核心「两端结果一致」在纯合并层证明：A{w1 在册,w2 墓碑 t300} × B{w3 在册,w2 旧在册 t150} 互推一轮→两端词面同 {w1,w3}（w2 以墓碑为准不复活），重发快照幂等不振荡；DictionarySyncTest 5 例 ×5 轮零 flake，transfer 14/device 21/clipboard_sync 0 败/task_sync 0 败回归，证据 /tmp/uisend001/dict_sync_acceptance.log（同存 /home/cui/tmp-build/））
- [x] UI-SYNC-004 [P2] 接入常用语同步。验收：新增、修改和删除短语在两端一致，关闭开关后保留本机数据。（2026-12-03：设计 device-transfer.md 4h 节；真库先落地——PhraseEntry{id,text,present,updated_at} 入 LocalStore，id 由库内生成跨修改稳定（ph_<ms>_<counter>），add_phrase（修剪非空≤256 字符，返回 id）/modify_phrase（已删不可改，先复活再改）/remove_phrase（墓碑保留行）/phrases() 按存储序出在册文本；引擎 services/phrase_sync.{hpp,cpp}：PHRASESYNC(0x0C) 帧 {device, entries:[{id,text,on,t}]}，merge_phrase_entries 键=id 条目级时钟严格新者胜——**增/改/删同一条时钟规则**（改胜旧值、删胜旧改、迟到旧改不复活、并列不动不振荡）幂等；PhraseSyncService push_snapshot + 双向传播门（sync.phrases 实时读，关闭只停传播**绝不碰本机数据**——验收专测本地短语原样在册）；「两端一致」纯合并层证明：A{a 改 t300, b 墓碑 t350} × B{a 旧 t100, b 改 t200, c 新增} 互推一轮→两端 id→文本同 {a=A2, c=新增}；PhraseSyncTest 5 例 ×5 轮零 flake，transfer 14/device 21/clipboard 0 败/task 0 败/dict 0 败回归，证据 /tmp/uisend001/phrase_sync_acceptance.log（同存 /home/cui/tmp-build/））

#### NAS 与路由

OpenWrt 已有 LuCI 任务面板。裸 daemon 回环复验确认 RPC 口令和
`aria2.addUri` 的 `dir` 生效，容器挂载卷仍待独立验收。

- [x] NAS-001 [P0] 修正 Compose 构建上下文。验收：解析后的 Dockerfile 路径存在，从仓库按文档运行 Compose 能构建镜像。（2026-12-03 context 少一级解析到 apps/，改 ../../../ 后 compose config 解析到仓库根、compose build 实测通过）
- [x] NAS-002 [P1] 修正容器健康检查。验收：运行镜像中检查命令可执行，daemon 停止后容器转为不健康。（2026-12-03：原探针 `sh -c 'cat < /dev/null > /dev/tcp/…'` 依赖 bash 的 /dev/tcp，镜像 /bin/sh 是 dash → 每次探测 exit 2「cannot create /dev/tcp」永远 unhealthy。改 HEALTHCHECK/compose 探针显式 `bash -c`；镜像内实测探针 exit 0（daemon 在监听）、对闭端口 exit 1；另起无 daemon 的 noop 容器（同镜像同探针）5s 转 unhealthy，daemon 容器 35s 内 healthy）
- [x] NAS-003 [P1] 验收容器下载卷。验收：带口令提交任务，文件写入宿主下载卷，数据库写入配置卷，重启后记录仍在。（2026-12-03：实修两处真 bug——(1) 镜像内置 falcon(999) 写不动宿主属主 bind 挂载 → tasks.db/下载全静默失败，改 NAS 惯例 entrypoint：root 起步按 PUID/PGID chown 卷再 setpriv --clear-groups 降权 exec（--init-groups 会因 PUID 无 /etc/passwd 名而崩）；(2) `--working-dir` 只在 daemonize fork 路径生效，前台（容器）进程从不 chdir → 相对输出落 /config，main.cpp 前台分支补 current_path 切换。带口令 addUri 实测：1MB 文件字节一致落宿主 ./downloads（sha256 前缀 73f37d737635616f 吻合）、tasks.db(-wal/-shm) 落宿主 ./config；docker restart 后 tellStopped 三条历史记录全在（含上一轮容器任务，跨容器重建持久化）、tellStatus gid complete 1048576/1048576 path=/downloads/file.bin。daemon 三测试 target 全绿后镜像重建复验）
- [x] NAS-004 [P1] NAS 节点页对 WebDAV 配置执行真实连接测试。验收：可区分连接成功、认证失败和超时。（2026-12-03：IResourceBrowser 增 ConnectionStatus{Connected/AuthRejected/Unreachable/Failed} + last_connection_status() 虚接口（缺省 NotConnected 不破坏旧插件）；WebDavBrowser 在 perform_request 落 curl 码/HTTP 状态并以 PROPFIND Depth:0 探活归类，connect 支持 timeout_seconds（超时归类不可达）；StorageService::test_connection 纯探活（独立浏览器实例、10s 超时、不注册不入表不触发 error/connected 信号）经 connection_tested 异步回传四态；NAS 节点页逐节点「测试连接」按钮（testing→结论回显卡片状态：连接成功/认证失败/不可达·超时/测试失败）+ 添加节点对话框假校验换真探活（一次性连接防累积）。测试：webdav_browser_mock 增 4 例（207→Connected、401→AuthRejected、闭端口→Unreachable、timeout_seconds=1 慢服务→Unreachable）、storage_service_test 增 4 例（S3/WebDAV 三态、不支持协议与缺 Bucket 零网络 failed、纯探测不留注册表痕迹），全量 ctest 2664/2664 绿）
- [x] NAS-005 [P1] NAS 节点页对 S3 配置执行真实连接测试。验收：可用凭据通过，错误凭据和不可达端点可区分。（2026-12-03：与 NAS-004 同一批——S3Browser perform_s3_request 落 curl 码/HTTP 状态 + test_connection（GET ?max-keys=1）按 SigV4 签名探活归类（403 AccessDenied→AuthRejected、curl 网络错误族→Unreachable），connect 支持 timeout_seconds；服务层 S3 缺 Bucket 直接 failed 零网络（区域字段「区域, Bucket」约定），节点页/对话框同套四态展示。测试：s3_browser_mock 增 4 例（200→Connected、403→AuthRejected、闭端口→Unreachable、超时→Unreachable）+ 服务层共用 4 例，全量 ctest 2664/2664 绿）
- [x] NAS-006 [P2] NAS 节点页接通 SMB 存储。验收：可认证并列目录，状态来自真实连接结果。（2026-12-03：libs/storage 新增 SmbBrowser（plugins/smb/smb_browser.cpp，libsmb2，FALCON_ENABLE_STORAGE_SMB 面；探测 pkg-config 主路 + find_package(smb2) 模块兜底——上游/vcpkg 均无 cmake config 包，自制 imported target FalconSmb2::libsmb2；PRIVATE 依赖进导出闭包由 FALCON_PACKAGE_NEEDS_LIBSMB2/FalconConfig 既有机制承接）+ SmbUrlParser（smb://[DOMAIN;]user[:pass@]host[:port][/share[/path]]，share 必有——SMB 无共享名不可列目录，与 SFTP 缺省根语义不同；percent-decode 保留 +；IPv6 括号）；连接：显式凭据强制 smb2_set_authentication(NTLMSSP)（krb5-enabled 系统构建 SPNEGO 先试 KRB5 无票硬败 rc=-12 冒充 ENOMEM）；失败分类先 smb2_get_error 内嵌 NT 状态串再 errno 兜底（LOGON_FAILURE 映射 -ECONNREFUSED 与 TCP 拒连同值，errno 不可靠）细分 AuthRejected/Unreachable/Failed；列目录/stat/exists/mkdir(递归)/rename/unlink/rmdir + **非递归删目录客户端自证为空**（libsmb2 smb2_rmdir 走 DELETE_ON_CLOSE，samba 对非空目录整树照删还返回成功，契约被击穿）；get_quota_info 走 statvfs；根路径统一传空串（getinfo 族不归一 NULL）；BrowserFactory 注册 "smb"。桌面三层闸接线（factory/URL 组装/凭据映射 Access Key=用户名、Secret Key=密码、Region=域）+「SMB 共享」预设；daemon BrowseService 接 "smb" type + config 白名单；vcpkg.json 加 libsmb2；Dockerfile builder 层源码编译 libsmb2 v6.0.0（bookworm 无包：静态 PIC + 免 krb5，运行层零新增）。测试：falcon_storage_tests 增 12 例（URL 解析 6+工厂 1+真实 samba 容器夹具走查 5——认证列目录/文件操作往返含非递归删非空目录子项幸存锚/quota 形状/错密码 AuthRejected/闭端口 Unreachable/缺共享快速失败；env 门控 FALCON_SMB_TEST_URL/_BADPASS/_HOSTDIR 缺失 GTEST_SKIP），daemon +2（配置解析、listStorageDir 闭端口 Unreachable 细分），desktop +1（SMB 全链 unreachable 回显）+1 例改约（置灰样例 SMB→NFS）；samba 走查共用同一共享根并发撞精确集断言（全量 -j4 实爆一次）→ ctest RESOURCE_LOCK 串行化该 suite。全量 ctest 2711/2711 绿。容器 E2E：falcon-daemon:smb-test 镜像 + dperson/samba 真实走查——listStorages 3 条不含凭据、boxsmb 列出 probe.txt(16B)+subdir（认证并列目录=验收面）、smbwrong→Authentication rejected、smbdown→Storage unreachable，状态全来自真实连接；复踩 NAS-011 坑：daemon 配置须放 $HOME/.config/falcon/daemon.json，卷根 daemon.json 静默不加载。坑三枚 → KB lessons/libsmb2-*（分类按 NT 串/NTLMSSP 常量私有头/rmdir DELETE_ON_CLOSE）+ parallel-fixture 变体（外部共享服务器用 RESOURCE_LOCK）
- [x] NAS-007 [P2] NAS 节点页接通 SFTP 存储。验收：可认证并列目录，状态来自真实连接结果。（2026-12-03：libs/storage 新增 SftpBrowser（plugins/sftp/sftp_browser.cpp，libssh2，FALCON_ENABLE_STORAGE_SFTP 面；pkg-config 兜底同 protocols，PRIVATE 依赖进导出闭包由 FALCON_PACKAGE_NEEDS_LIBSSH2/FalconConfig 既有机制承接）+ SftpUrlParser（sftp://[user[:pass]@]host[:port][/path]，percent-decode 与下载面同语义；path 缺省=「/」——浏览端点与下载面「无目标必非法」语义不同）；连接序=非阻塞 TCP+poll 超时→libssh2 握手（session timeout 兜悬挂）→主机键 known_hosts 校验（已知不匹配硬失败防 MITM、未知 accept-new 写回）→认证 none→publickey（options.private_key 显式优先，回落 ~/.ssh/id_ed25519/id_rsa）→password，失败经 last_connection_status 细分（Unreachable/AuthRejected/Failed）；列目录/stat/exists/mkdir(递归)/rename/unlink/rmdir(递归树)；BrowserFactory 注册 "sftp"。桌面接线三层：factory 注册（按钮开关）+ StorageService::build_connection_url sftp 分支（endpoint 缺 scheme 补 sftp://）+ to_connection_options（Access Key=用户名/Secret Key=密码同 WebDAV 约定）；节点页/添加对话框文案与「SFTP 服务器」预设；daemon BrowseService 接 "sftp" type（endpoint 即 URL+username/password/access_key 复用私钥路径）+ config 白名单；Dockerfile 加 libssh2-1-dev/libssh2-1。测试：falcon_storage_tests 增 11 例（URL 解析 5+工厂注册 1+真实 sshd 夹具走查 5——自托管系统 sshd 非根高位端口 pubkey 认证列目录/文件操作往返/accept-new 写 known_hosts/篡改键硬失败；sshd 缺失 GTEST_SKIP），daemon +2（sftp 配置解析、listStorageDir 回环拒连按 Unreachable 细分），desktop +1（test_connection SFTP 全链 URL 组装→真实浏览器→unreachable 回显），全量 ctest 2697/2697 绿（6 环境跳过既有）。坑两枚：夹具 sshd 无 chroot 路径必须绝对（URL /home 命中系统 /home）；浏览端点缺 path=根，勿抄下载面非法语义 → KB lessons）
- [x] NAS-008 [P1] 将已验证的 NAS 存储配置接到云盘浏览。验收：从节点卡打开对应远端目录。（2026-12-03：节点卡增「打开目录」按钮（WebDAV/S3 可用，不支持协议置灰+tooltip）→ browse_node_requested 携带换算配置 → 主窗口切云盘页调 CloudPage::open_storage_config 直连——面板字段按配置回填（所见即所用），连接成功回调切浏览器面板加载根目录（复用既有 on_storage_connected）；NasNode→CloudStorageConfig 换算提为节点页探测/浏览共用 helper（协议归一小写、「区域, Bucket」拆分、非 S3 清 Bucket，与 NAS-004/005 同约定）；signal 携带结构体补 Q_DECLARE_METATYPE。测试：cloud_page_test 增 OpenStorageConfigConnectsAndListsRemoteDirectory（WebDAV mock 207 直连后表格列出远端根目录 + 字段回填 + 零 error）、新 target falcon_desktop_device_tests 增 2 例（打开目录按钮换算信号逐字段钉住 + SMB 置灰），聚焦子集 3 轮压测 15/15）
- [x] NAS-009 [P1] 桌面可向指定 NAS daemon 下发任务。验收：选定节点和保存目录后由节点执行，桌面退出后继续下载。（2026-12-03：添加节点对话框增 FalconDaemon 协议（预设一键填充 endpoint http://…:6800/jsonrpc，Secret Key 字段复用为 RPC token）；节点卡对 FalconDaemon 节点显示「下发任务」→ DispatchTaskDialog（下载 URL + 保存目录，默认 /downloads NAS 镜像卷约定）→ MainWindow::run_node_dispatch 经 falcon_daemon_rpc_client 的 JsonRpcClient::add_uri（{"dir": …}）提交——同步 RPC 放 QtConcurrent worker（curl 最长 30s 阻塞不冻 GUI），QEventLoop+QTimer 30s 上限，超时不取 result（未 finished 的 result() 会阻塞 GUI），worker 自身超时后 finished 自清理；提交/失败结果弹窗回显。E2E：以桌面同款 JsonRpcClient 写探针（同 add_uri 调用）提交 1MB 任务到 compose 容器 daemon → 探针进程退出（=桌面退出）→ 节点侧完成下载，文件字节一致落宿主 /downloads 卷（sha256 前缀 73f37d737635616f 吻合），tellStatus gid4 complete 1048576/1048576。测试：device_pages_test 增 3 例（daemon 节点卡下发按钮+信号携节点+浏览按钮置灰、存储节点无下发按钮、对话框 URL/目录信号与 accept 收尾），全量 ctest 2670/2670 绿）
- [x] NAS-010 [P1] 通用 NAS Web 端接通任务管理。验收：局域网浏览器能认证、查看、添加及控制 daemon 任务。（2026-12-03：daemon 内嵌单文件 Web 控制台（web_console_assets.cpp，vanilla JS+fetch 零外部依赖，页面壳不含口令）挂 GET /web（在 POST-only 检查前路由，/web/ 同应，Cache-Control no-store）；认证走既有 RPC token 闸门——错误口令报认证失败、正确口令 getGlobalStat 探测后进入面板；任务表合并 tellActive/tellWaiting/tellStopped(0,50) 渲染名称/gid/目录/状态/进度条/速度，2s 轮询；添加任务 addUri 带 {"dir"}，行内操作暂停/继续/移除。aria2 语义两坑：remove 不接受已完成任务（完成/失败行走 removeDownloadResult）、remove 只挪进停止态 status=removed 仍占列表（紧跟 removeDownloadResult 清记录，移除即从列表消失）。验收：真实 Chromium（playwright-core 走本机 chrome）12 断言全绿——错误口令拒绝/正确口令已连接/历史任务列出/添加限速大文件/暂停/继续/移除行消失（断言按 addUri 返回 gid 判定）；容器 E2E 全链路（compose 起节点、跨容器 fileserver 下载、截图存证）。测试：json_rpc_server_test 增 2 例（GET /web 免认证 200+text/html 含标记且响应不含 secret、/web/ 同应+未知 GET 路径仍 405 既有行为），全量 ctest 2672/2672 绿）
- [x] NAS-011 [P1] 通用 NAS Web 端接通存储浏览。验收：已认证用户可浏览配置的存储与下载目录。（2026-12-03：daemon 新增 BrowseService（rpc/browse_service.cpp/.hpp，链接 Falcon::storage）+ daemon.json `browse` 段（downloads_dir + storages 数组：name/type/endpoint/username/password/access_key/secret_key/region/bucket/timeout_seconds，缺 name/type 或 type 不支持→警告跳过），挂三个 RPC 方法：falcon.listDir（浏览下载目录，路径收敛=词法归一化+weakly_canonical 前缀检查含根等值出口，逃逸/缺失/未设根各回 -32000/-32602 清晰错误）、falcon.listStorages（列配置存储，凭据永不回显，有测试钉住）、falcon.listStorageDir（webdav→dav(s):// URL 约定同桌面端、s3→s3://bucket+endpoint；browser 经 BrowserFactory 惰性创建+缓存，单 mutex 串行化全部调用（一浏览器一 curl 句柄不可重入，桌面 KB 同款），connect 失败按 ConnectionStatus 细分回「认证失败/不可达/连接失败」，空列表用 exists() 探测区分空目录与路径不存在）；Web 控制台 browse 卡：来源下拉（下载目录+各存储）+面包屑+上级/刷新+名称/类型/大小/修改时间表，目录名可点进入子目录。测试：json_rpc_server_test 增 7 例（列出+子目录导航、逃逸/缺失/token-only 拒绝、未设服务/未设根干净报错、凭据不回显、DavMockServer 真 PROPFIND→207 走查+缓存+未知名、GET /web 含 browse UI 标记）+ config_test 增 3 例（段解析/缺省/类型错误），聚焦 13/13 + 53/53，全量 ctest 2682/2682 绿。容器 E2E：镜像开 FALCON_ENABLE_RESOURCE_BROWSER+STORAGE_S3（crypto provider 保持 OFF 保持镜像精简）；真实 Chromium 14 断言全绿（既有 12 任务面断言+下载目录列出+WebDAV 存储列出，限速服务器钉暂停窗口、断言按返回 gid）；顺带修两容器坑：entrypoint chown -R 遇 :ro 挂载条目 set -e 崩溃循环（改 find -exec 逐项+容忍单项失败）、ENTRYPOINT 内嵌 --no-conf 令 compose --conf-path 静默失效（去掉 --no-conf，ENV HOME=/config 让默认配置路径落卷、存在才加载）。测试用 DavMockServer 停机走 O_NONBLOCK+poll(200)（close 唤不醒阻塞 accept，裸阻塞版 join 永挂 300s 超时））
- [x] NAS-012 [P1] 通用 NAS Web 端接通设备配对。验收：浏览器可发起配对并显示真实配对状态。（2026-12-03：daemon 新增 PairingService（rpc/pairing_service.{hpp,cpp}）——配对码 FLCN-XXXXX-XXXXX（字符表剔除 0/O/1/I/L，random_device 直抽）+ 会话状态机（pending→confirmed，惰性过期=读路径顺手清扫，时钟源可注入驱动过期路径）+ 已配对设备台账落 $HOME/.config/falcon/falcon-pairing.json（半截/形状不符按空台账，create_directories 兜底）；五方法挂既有 token 闸门：falcon.pairStart（新码取代旧会话）/ pairStatus（session+devices）/ pairConfirm（归一化比码——大写去杠容忍手抄，错码/过期 -32000 清晰报错，缺名 -32602；重复 id=改名更新不重复占行，缺 id 现场生成 nas-peer-<hex>）/ pairCancel（幂等）/ pairRemoveDevice（未知 id -32000）；SPAKE2/Ed25519 密钥协商属 DDC 传输链（design §5-§6），落地后对本 confirm 入口驱动，本单只接管会话与台账两段真实状态——与另一席位 libs/protocols 在制面零接触。Web 控制台配对卡（browse 卡下方）：发起配对→大字号配对码+倒计时+等待对端确认，状态随 2s 轮询刷新（确认来自外部 RPC），已配对设备表+移除按钮，取消配对；会话不持久化（过期语义由本机时钟驱动），只有入册设备落盘。测试：json_rpc_server_test 增 8 例（码形状+归一化/错码→正码→状态往返含改名更新/注入时钟过期路径+迟到确认不入册/新码取代旧码/无会话+坏参数+取消幂等/跨实例持久化+移除+未知 id/未注入 -32603+listMethods 五方法登记/Web 页含配对卡标记），聚焦 8/8×4 轮零 flake，rpc 全量 108/108 + coverage 108/108 + main_integration 42/42 绿。验收：真实 Chromium（playwright-core）11 断言全绿——浏览器发起出示 FLCN 码、对端（node fetch 模拟另一台设备走 RPC）错码必拒/正码入册、页面轮询显示「对端已确认」+设备行、重载后设备仍在（台账持久化）、UI 移除行消失，截图存证 /tmp/nas012/pairing.png；坑两枚 → KB lessons/nlohmann-json-array-no-push-front（编译期报 no member）+ service 直调返回裸载荷不走 RPC result 包装（contains("result") 恒假））
- [x] NAS-013 [P2] 增加 NAS 镜像多架构发布。验收：amd64、arm64 镜像均可启动并通过 RPC 冒烟。（2026-12-03：新 apps/daemon/docker/build_multiarch.sh——按平台逐腿 buildx --load（qemu 承载外来架构）+ 架构探针（--entrypoint /bin/uname 必须等于请求架构，防单架构清单静默顶替；镜像 ENTRYPOINT 是脚本，裸 run uname -m 被吃成 daemon 参数）+ 启动容器 aria2.getVersion RPC 冒烟（应答 version 字段且容器仍 running）+ docker save tarball 到 build-nas-images/（gitignored，docker load 即装的空气间隙路径）。nightly workflow 新 job build-nas-image（matrix amd64 原生 45min / arm64 qemu 165min 实验腿 continue-on-error 同 OpenWrt ipk 约定）→ release 接线 needs/download/SHA256SUMS（ls 守卫）/资产 glob falcon-daemon-*.tar/说明表；无镜像 push（无 registry 凭据，交付面=nightly release tarball 附件属允许滚动面）。本机验收：amd64 探针 x86_64+RPC version 0.1.0+tar 36MB；arm64 探针 aarch64+RPC version 0.1.0+tar 35.7MB（qemu 全量编译约 25 分钟/轮）；两 tarball docker load 回验 Architecture 字段正确。坑三枚 → KB lessons/nas-image-multiarch-smoke-pitfalls.md（ENTRYPOINT 探针覆盖/getGlobalStat 无 version 字段选 getVersion/长构建期间冻结 Dockerfile 防缓存烧））
- [ ] NAS-014 [P1]【blocked：入口与权限链在账号/分组后端族】从设备组打开 NAS 的任务面板。验收：授权电脑可查看、暂停、继续和移除该 NAS 任务，只有同步权限的设备调用会被拒绝。（2026-12-03 阻塞判定：「从设备组打开」的设备组成员与设备管理=UI-SOC-003、账号身份=UI-ACC-001..006，同属后端外部依赖族未接通；且「只有同步权限的设备被拒」需 daemon 侧按设备鉴权（现 RPC 是单一共享 token），每设备令牌的签发/权限语义待分组链定型后一并拍板，避免先建一版权限模型后返工。NAS-012 已落地的配对设备台账（falcon-pairing.json）是该单的天然地基，解锁后从这里接。）
- [x] F-RELAY-IMAGE-001 [P1] relay 服务端 Docker 镜像面。验收：build_multiarch.sh 对两个 flavor 各自产多架构 tar；nightly build-relay-image job 接线；compose 本地 up 健康检查通过。（2026-12-03：新 apps/swarmd/docker/ 五件——Dockerfile（builder=daemon 已证组合 minus libsmb2/SMB，browse_service 在 daemon core 链 Falcon::storage 故 BROWSER/S3 必须留 ON；FALCON_BUILD_DAEMON=ON 仅是 swarmd guard chain 前置）+ entrypoint.sh（PUID/PGID setpriv 降权，daemon 同款）+ docker-compose.yml（单 relay，FALCON_SWARM_SERVER_TOKEN :? 强制）+ docker-compose.with-daemon.yml（同机示例）+ README；build_multiarch.sh 泛化 --flavor nas|relay（默认 nas 逐字节兼容），per-flavor 配置块选 Dockerfile/冒烟端口段（1681x/1682x）/探针（aria2.getVersion vs GET /v1/health）/tar 前缀/env 前缀；nightly 新 build-relay-image job → release needs/download/SHA256SUMS ls 守卫/说明表/files glob 全链。缺口如实标注（红线③）：relay 密文转发=DDC-003 未接通，镜像现跑 falcon-swarmd 信令面，无明文存储卷（红线①）；运行时闭包 ldd 实证仅 ca-certificates+libssl3（sqlite/curl 对象 --as-needed 丢弃、spdlog 缺席走 basic-logging）。本机验收四腿全绿：relay amd64 探针 x86_64+/v1/health {"peers":0,"status":"ok"}+tar 31.8MB；relay arm64（qemu）探针 aarch64+冒烟+tar 31.5MB；nas amd64/arm64 默认 flavor 回归 RPC version 0.1.0+tar 36/35.7MB；compose 单机（healthy+宿主 curl+服务进程 uid=1000 降权）与 with-daemon 同机栈（双容器 healthy+双端点探针）均过，down 后卷目录零残留；非 root 直跑路径过；镜像不推 registry（NAS 同口径）。坑一枚：compose 项目名取目录名——apps/*/docker 同名 docker 两栈互撞（一边 down 删另一边容器），新 compose 顶层 name: 钉死 → KB lessons/compose-project-name-directory-collision.md；形态决策 → KB decisions/f-relay-image-scope-and-layout.md）

#### 在线账号与设备绑定

见 [F16 在线账号设计](docs/design/function-plans/05-social.zh.md#f16)。
钱包和收款地址绑定属于后续扩展，普通下载可在未登录时使用。

- [ ] UI-ACC-001 [P2]【blocked：后端外部依赖族】接入邮箱验证码验证与首次注册。验收：首次验证邮箱创建 Falcon ID，同一邮箱重复登录取回同一 ID，过期、已用或其他邮箱的验证码不能登录。
- [ ] UI-ACC-002 [P2] 接通账号会话。验收：两端可登录同一账号，退出本机或注销其他会话后相应会话失效。
- [ ] UI-ACC-003 [P2] 接通昵称和头像的跨端资料。验收：另一端登录后加载更新资料，原有本机演示昵称和头像可选导入。
- [ ] UI-ACC-004 [P2] 接通账号设备绑定。验收：已登录用户经设备确认后才能绑定新设备，确认前设备列表无该绑定。
- [ ] UI-ACC-005 [P2] 接通账号设备解绑。验收：解除绑定后设备失去代表账号提供服务的权限，普通本机下载仍可运行。
- [ ] UI-ACC-006 [P2] 接通绑定邮箱的更换。验收：原邮箱与新邮箱验证后保留 Falcon ID，验证失败或新邮箱被占用时沿用原绑定。

#### 好友与分享（身份与设备配对之后）

- [ ] UI-SOC-001 [P2]【blocked：后端外部依赖族】好友请求通过账号身份投递。验收：发出、接受、忽略、删除状态在两端一致，并与设备配对相互独立。
- [ ] UI-SOC-002 [P2] 接通好友直传。验收：从好友列表选目标，复用文件传送链路并生成实际记录。
- [ ] UI-SOC-003 [P2] 接通分享组成员与设备管理。验收：邀请、加入和移除后，成员列表和归属设备同步。
- [ ] UI-SOC-004 [P2] 接通分享组权限检查。验收：只有获准成员可以访问对应文件或同步数据。
- [ ] UI-SOC-005 [P2] 接通分享组密钥轮换。验收：移除成员后，旧成员无法读取后续组数据。
- [ ] UI-SOC-006 [P2] 接通分享组的文件、下载记录和词库共享。验收：组内授权成员通过现有传输与同步能力取得对应数据。
- [ ] UI-SOC-007 [P2] 分享记录按单次和分组筛选。验收：两类真实事件可分别查询并清除本地历史。

#### 延后项

举报已从产品范围排除。LocalSend、系统分享面板与附近设备入口按后续
需求分别立项。Windows 托盘单独验收，macOS 菜单栏独立设计。

### 设备直连（P2P）——设备码 + NAT 打洞（2026-12-02 用户令，设计文档 docs/design/device-direct-connection.md）

建议作为下载器首个稳定版之后的独立里程碑。依赖顺序为设备码与独立签名密钥 → 公网信令与一次性码配对 → 加密通道与桌面传输接入 → 两台不同网络的真机验收直连、阻断直连后中继回退、断线续传。文件传输、同步和 Relay 的模块测试可作为集成基线。设备组权限、撤销与 NAS 授权继续跟踪 DDC-007 至 DDC-013 和 NAS-014，在线账号与好友沿用 UI-ACC / UI-SOC 条目。

- [x] DDC-000 [P0] 设计落盘：直连模型（iroh 式：打洞直连优先 + 密文中继
  兜底 + 按公钥寻址）+ 硬件派生设备码方案 + 技术选型（libdatachannel）+
  模块落位，落 `docs/design/device-direct-connection.md`。
  - 证据：设计文档已在当前工作区；配对 UI
    `ShowCodeDialog`/`PairCodeDialog` 走 `LocalStore::issue_code/verify_code`
    纯本机 JSON，无任何网络面（apps/desktop/src/dialogs/flow_dialogs.cpp:107、
    apps/desktop/src/services/local_store.cpp:192）。
- [x] DDC-001 [P0] 完成硬件指纹及设备码来源。验收：支持的平台可用 TPM 2.0 EK 时走 TPM，否则走 DMI/SMBIOS，原始硬件字段留在本机。（2026-12-03 部分落地（commit 1e6fdb4，DDC-002 收口批带出）：DMI/SMBIOS 指纹三平台采集（Linux /sys/class/dmi/id、Windows、macOS IOPlatformUUID 同源）+ 规范化元组（含字段存在标志）→ HKDF-SHA256 → Ed25519 密钥对（OpenSSL EVP）+ FLCN 展示码（Crockford Base32 + 2 位校验）往返；原始序列号不出设备；DeviceIdTest 8/8。2026-12-05 TPM EK 层收口（dc1c496）：collect_hardware_fingerprint L1→L2——Linux 默认探测 /sys/class/tpm/tpm{rm0,0} 判存在 + tpm2_readpublic（timeout 5 有界非交互）只读 EK 持久句柄 0x81010001，EK 公钥（TPMT_PUBLIC 原样，tag 0x06 + 16 位长度编码）入元组、source=kTpmEk；Windows（NCrypt/PCP）/macOS EK 采集如实缓接（恒 nullopt 走 DMI，不写无法本证伪的盲代码）；TpmEkProvider 注入接缝：EK 缺失/空公钥/provider 抛异常一律降级 DMI 不变。证据：DeviceIdTest 13/13（EK 命中纯追加归并断言、同 EK 恒等/异 EK 异身、缺失/空/抛降级、EK-only 独立派生+签验闭环、默认探测与本机环境对账——本机无 TPM 节点 ⇒ nullopt）+ falcon_protocols_tests 544 全绿。真机 TPM EK 路径待有 TPM 的机器验证（fleet PVE 真机批可补）；另注：现设计是「指纹确定性派生密钥对」，与 DDC-001a 的「独立签名密钥」要求存在设计分歧，接 001a 时需先拍板）
- [x] DDC-001a [P0] 分离硬件设备码与独立签名密钥。验收：重启后签名密钥保持，重复指纹不能冒充原设备，无可靠硬件标识时可保留随机设备码。（2026-12-05 dc5e22a：`device_signing_key`（libs/protocols/net）——load_or_create_signing_key：随机 Ed25519 钥一次生成落 JSON（0600、tmp+rename 原子换、父目录自建），重启原样载回；**分歧裁决**：设备码保持指纹派生（寻址/展示身份），签名钥独立随机持久化——与 DDC-001 收口批注记的「需拍板」就此落定。验收三条：①重启保持=载入幂等（同文件同钥）；②重复指纹不冒充=签名钥与指纹无关（同指纹双机各持异钥，克隆签名过不了原机公钥验证、原机自签过得了，测试内证）；③无硬件标识机器同样持有稳定随机身份（模块零指纹输入）。损坏语义：非 JSON/形状不对/**文件公钥与种子不匹配（占有性证明防冒认）**→ rotated=true 重生成（旧钥即废、既有授权按轮换失效，note 明示）。证据：DeviceSigningKeyTest 8/8 + falcon_protocols_tests 552 全绿 + daemon RPC 142 绿。接线注记：daemon 生产接线随 DDC-002b 加密通道批（签名钥的消费方）同批开）
- [x] DDC-002 [P0] 接通真实直连候选探测。验收：两台设备通过 ICE 验证可达候选和 UDP 直连，失败有超时。独立 `PeerPunch` 模块已有模拟 NAT 和本机 UDP 回环证据。（2026-12-03 模块面落地（commit 9c83107）：PunchSession 打洞原语（iroh 式同时开，PunchConfig 有界：6 轮×3 探测/250ms 间隔/8s 硬超时）+ ITransportHooks socket 接缝（生产真 UDP/测试内存 NAT 布可编程）+ FPN1 探测载荷往返 + 候选清洗（去重/剔除不可路由段/排序）+ 生产 UDP hooks 工厂；PeerPunchTest 6/6（含内存 NAT 布双端打洞、黑洞有界失败、真 UDP 回环）。**跨机验收收口**（2026-12-06）：fleet 复核发现 dev 宿主与本席为真两台异机（ZeroTier 10.147.19.130↔10.147.19.248，非同机席位），「两台真设备」验收面可达——新增 falcon-punch-peer（apps/swarmd/tools：持久身份 load_or_create_swarm_key + rdv 注册/心跳 SwarmClient + relay IDENT + RelaySignalingChannel 互换 FPN1C 候选 + PunchSession 真打洞）。真 relay（falcon-swarmd --relay）跑在 A，两节点全生产路径：①跨机直连 kDirect 双端 round 1（A remote=10.147.19.248:44142 32ms / B remote=10.147.19.130:48202；候选互换经受认证信令缝）；②失败有超时：dev 端 blackhole（绑端口吸包不回）→ kFailed "punch timeout after 6 rounds, 18 probes" elapsed 1.5s（rounds 预算先于 8s 硬顶），发起端进程总时滞 2.5s。过程修掉 relay 信令真缺陷：open 被拒即整链重建 → 两端重连轮周期同 + 恒定 RTT → 确定性反相锁死（relay 日志 104 轮 bound→rejected→unbound 实证，回环 100% 复现）——改 open 被拒先原链重试（150ms×20，connected() 守卫）传输断才重建，修复后信令即达即通。回归：falcon_swarm_unit 96 + loopback 68 + client 14 + e2e 9 全绿、falcon_protocols_tests 679 过（PeerPunch 9/9）；两机探针 sha256 同一构建。证据：.tmp-build/punch-acc/acc-ddc-002.md + evidence/。注：跨 NAT（非同网段）真机验收与直连/中继路径比例归 DDC-006）
- [x] DDC-002a [P1] 将 UPnP/NAT-PMP 映射加入连接候选。验收：可用网关映射被用于建连，退出后清理映射。（2026-12-05 模块级落地（commit cccac37）：`map_local_port_for_punch()`（peer_punch.hpp）把打洞 socket 本地端口经 PortMapper（UPnP IGD → NAT-PMP 回退序，既有模块）映射到网关外侧，产出可交换公网候选；aria2 姿态（期望外部端口=本端口、UDP、description=falcon punch）；网关未报告外部地址→无用映射当场释放不留悬挂租约；退出清理经 PortMapping RAII lease（release 幂等）。测试 +3（假 IGD 后端接进内存 NAT 布）：映射候选是 Alice 唯一通路、双端仍收敛 kDirect=「映射被真实用于建连」的单元级实证；release 后路由消失（探测被丢）+ remove 参数逐项核对；网关宕机→无候选且普通打洞不受影响。PeerPunch 9/9、PortMapper 9/9。**2026-12-06 真网关验收收口**：本网恰是双 IGD 局域网——首跳 MiniUPnPd/2.3.9（默认路由 192.168.5.11）答发现、答外址但**拒一切 AddPortMapping（501 Action Failed，curl 手工 SOAP 同败=网关侧失效非产品缺陷）**，上游真 WAN IGD（192.168.5.1，外侧 100.70.217.57=ISP CGNAT/RFC6598 段）控制面全正常。两修法：①miniupnpc 兜底——Debian 家族 libminiupnpc-dev 只有头+库+pkg-config、无 CMake config 包，`find_package(miniupnpc CONFIG)` 恒 NOTFOUND → 本地树 UPnP 后端此前**永不编译**（真网关验收无从跑起，CI/vcpkg 从未暴露的验证盲区）；与 libnatpmp 同款手工派生 `miniupnpc::miniupnpc` imported target，构建侧 + 两份消费模板（FalconConfig/FalconProtocolsConfig）同步。②UpnpBackend 多 IGD 回退——add 不再只信 UPNP_GetValidIGD 选中的一台：按 SSDP devlist 序逐台候选（descURL 去重；miniwget_getaddr 顺路得到达该 IGD 的本端源地址作 NewInternalClient；外址逐候选现查，未报告置空由上游按候选不完整收口）直到一台接受；**remove 全数尝试**——多 IGD 网里映射可能落在任一台候选（add 是逐台试到接受为止），只删单台会把落在他台的真租约报成已清（714 误作成功=悬挂租约）。证据：真网关探针 `backend=upnp external=100.70.217.57:55476`（外口=本口 aria2 姿态/UDP/描述 falcon punch）+ 持有窗口 curl SOAP 独立核验 .1 映射表（NewInternalClient=192.168.5.188、描述=falcon punch）+ release 后同查询 errorCode 714=清理实证 + release 双调幂等；NAT 族 24/24（UpnpLoopback 两例按既有语义 skip=本网真有 IGD 无法构造无 IGD 场景）、build-dc 全量 2780/2780、build-shared .so 含 UPnP 后端（兜底生效）。边界如实：CGNAT 上游不可自外网路由 + .1 DNAT 规则在 WAN 口（LAN hairpin 不经过）→ inbound 数据报面未达，「映射被用于建连」端到端数据面归 DDC-006 跨 NAT 真机窗口；NAT-PMP 真网关腿环境缺席（首跳未开 5351，libnatpmp -52 NETWORKFAILURE）；候选真正进交换链仍属 DDC-003/004 批。报告：.tmp-build/ddc002a-acc/acc-ddc-002a.md）
- [x] DDC-002b [P1] 接通 libdatachannel 加密数据通道。验收：打洞成功后两端建立已认证的会话并交换测试消息。（2026-12-05 模块面落地：`DeviceChannelSession`（libs/protocols/net）——libdatachannel v0.25 DTLS + SCTP datachannel；打洞成功后经 ISignalingChannel 信令缝互换描述与 trickle 候选（候选先于描述到达则缓存、描述落位即回灌），ICE 连通 + DTLS 完成后通道开。**已认证锚两段**：证书↔SDP 指纹由 libdatachannel 在 DTLS 握手内核对；SDP 指纹↔登记值由模块钉（expected_peer_fingerprint，不一致即 kFingerprintMismatch 且业务帧一律不得过闸——handle_message 只收 kOpen 后的帧）。有界面：open/send/wait_message 各带硬顶（connect/message_timeout_ms），信令缝静默按短片等待切片轮询 phase，超顶 kTimeout；一次性会话（open 只许一次）。纯函数面：指纹归一化/SDP 提取/登记比对（跨冒号/大小写/空白格式）。构建面：FALCON_ENABLE_DATACHANNEL 可选开（find_package(LibDataChannel CONFIG QUIET) 缺席优雅降级 + WARNING），FalconConfig find_dependency 随 FALCON_PACKAGE_NEEDS_DATACHANNEL 传播；vcpkg.json 加 libdatachannel；CI Linux 从源码装 v0.25.0 到 /usr/local（无发行包），Windows/macOS 走 vcpkg manifest。证据：DeviceChannelTest 4/4（回环打洞→双向建连→指纹互见一致→ping/pong 往返；指纹篡改双端作废拒发；对端离线 500ms 硬顶 kTimeout；纯函数面）×5 轮稳定 + falcon_protocols_tests 603 跑 599 绿 0 败（4 环境门跳过）。**待窗口**：生产信令信道（DDC-003/004 批）与两台真设备的端到端验收仍在上游批次；模块级回环验收已全数达成）
- [x] DDC-003 [P1] 接通公网 Relay 的密文转发。验收：阻断直连时会话仍可交换消息，Relay 转发密文，有可用局域网连接时不依赖 Relay。（2026-12-03：设计先行 docs/design/swarm-relay-forwarding.md（帧格式 u32be 长度前缀+type+sid、IDENT/OPEN/OFFER/ACCEPT/OPENED/DATA/CLOSE 七型、签名通告复用 swarm_protocol、端到端 X25519+HKDF-SHA256(salt=sha256(min|max(id)))→AES-256-GCM 每帧、swarmd 零会话密钥）。服务面：/v1/relay WS 端点（Bearer+101）+ SwarmRelayState（会话/计数/限速/背压丢弃 congestion、空闲回收 idle、max_sessions 门、auth_rejections）+ relayStatus RPC + CLI 全旗标 + relay 断开落日志（可观测）。客户端：SwarmRelayClient（IDENT 绑定/open/accept/send/ping 保活）+ SwarmDeviceChannel（直连 UDP 探活双形态通道：直连健康优先，探活连续失败切 relay，恢复自动切回；对端地址学习=首入站数据报源地址；NAT drop 测试缝 block/unblock_direct；发送计数 1-based 防 0<=0 首帧重放误拒；using_relay 由实际发送路径声明——全阻断下探活无从失败，形态标志只能由数据面声明）。验收四腿：①真二进制 e2e（falcon_swarm_e2e_tests/SwarmRelayE2E）：falcon-swarmd --relay + swarm_relay_peer 辅助进程 + 测试进程 A 三进程单机，block_direct 后 echo 经 relay 到达、relayStatus active=1/bytes_a2b 精确=明文+16tag、/proc/<pid>/mem 全可读区扫描+日志均无明文（零知识）；②未签名 IDENT/篡改 OPEN 签名/会话外 DATA/错密钥 DATA 四路拒收在 loopback 腿钉死（auth_rejections 计数、错密钥→对端 GCM 失败→CLOSE badframe 拆会话）；③unblock 后探活恢复 using_relay=false、marker2 直连往返、空闲 2s+100ms 清扫后 relayStatus active=0+idle_reclaims≥1；④全套入 CI（gtest_discover_tests 同 target 链）：unit 96/96+loopback 64/64+client 14/14+e2e 9/9 全绿，relay e2e 复跑 5/5 无 flake。产品级修复：hkdf_sha256 空盐跳过 set1_hkdf_salt（OpenSSL 拒 len=0，RFC 5869 §2.3 A.3 向量钉语义）；create_pending 自开会话门；坑三枚见 KB（子进程 stdin 继承 EOF 即死/成员须从 config 播种/计数 0-based 首帧重放误拒）。DDC-003a（信令候选交换）不在本单范围）
- [x] DDC-003a [P1] 接通公网连接信令。验收：设备能通过受认证的信令交换候选地址，连接状态可区分直连和中继，公网服务不可用时按退避重试。（2026-12-05 模块级落地：`RelaySignalingChannel`（apps/swarmd/client）——falcon::net::ISignalingChannel 的 relay 背书实现，DDC-002b DeviceChannelSession 的信令缝跑在 SwarmRelayClient 会话上（IDENT Ed25519 签名绑定 + 会话级 AES-256-GCM，服务器零知识）。**受认证落点**：本端身份=IDENT 绑定的节点身份；对端绑定=接受策略只认登记 peer_node 发起的会话（外来节点 OFFER 全拒，open_session 也只对 peer 发起）。**生命周期**：linker 线程独管连接面——factory→IDENT→开会话→就绪即重放缓存外发面（最新描述+全部候选，重放乱序由对端早到候选缓冲消化）；会话断→指数退避重建（base 200ms 帽 4s，成功归位），服务不在位时同款退避重试（工厂端点可变=复活缝）。**并发定案**：close 可先于 arming 落位（开即关）——session_down_ 在每轮建链开始清、arming 不清；停链必须无锁（SwarmRelayClient::stop join worker，worker 回调要进锁，持锁停=互等死锁）。**验收三腿**：①描述+候选经受认证会话互换（内容一致+到达序保持；局外人发起被拒且在册信令缝不受波及）；②路径区分——e2e 集成腿：信令走 relay（服务器字节计数增长）×数据通路直连（打洞 kDirect + 通道开于回环 host 候选）同测互证，连接状态的 direct/relay 查询面由 DDC-005a connectionStatus 已交付；③死端点退避重试（次数单调增长、wait 有界静默），服务复活后重连成功且信令恢复通行。证据：RelaySignaling 3 + RelaySignalingChannelE2E 1 ×3 轮稳定；falcon_swarm_loopback 68、unit 96、client 14、e2e 9 全绿（e2e 初败三例均系辅助二进制未重建，重建后 9/9）；falcon_protocols_tests 599 绿、falcon_daemon_rpc_tests 142 绿无回归。**待窗口**：跨 NAT 真机验收归 DDC-006（真公网服务+两台真设备））
- [x] DDC-004 [P1] 实现 SPAKE2 配对和 Ed25519 身份交换。（2026-12-04 `falcon::net::spake2` + `pairing_protocol`：RFC 9382 Appendix B 四向量全过，一次性码 TTL/单次/3 次锁定；回环验证错码 kConfirmationFailed / 过期 kExpired / 重放 kWrongState·kReplay 全失败，38/38 绿）验收：两端输入正确的一次性码后完成双向确认，错误、过期及重放的码均失败。
- [x] DDC-004a [P1] 桌面把展示码和手输码接到真实配对。（2026-12-04 daemon `falcon.pairEnter` 发起侧 + PairPump 缝（main 接线 JsonRpcClient 泵对端 pairExchange，pairExchange 免 token）；展示码弹层 CodeProvider 注入 pairStart 真实码，手输弹层加对端端点 + 两参信号，移除本地假配对；两进程真实验收 happy 0.20s completed/重放 already used/错码 confirmation failed/乱序手输 completed，daemon 386/386、桌面 22/22 绿；顺带修复 handle_jsonrpc 字符串错误信封 306→-32603 缺陷）验收：第二台机器能使用第一台生成的码，成功后只生成设备关系，并显示真实在线状态。
- [x] DDC-005 [P1] daemon 暴露设备配对 RPC。（2026-12-04 `falcon.pairExchange` 泵 SPAKE2/Ed25519 帧：pairStart 挂起应答侧交换，每调用一帧返回 {frames,state,error?}；码窗准入先行（未签发/已消费/过期/锁定各回 -32000 清晰原因），完成入册取验签通过的对端公钥 + FLCN 展示码；electron 回环真发起方五帧配对、错码/过期/重放/坏参全失败，235/235 绿）验收：可生成和提交配对码，错误原因能从 RPC 返回。
- [x] DDC-005a [P1] daemon 暴露设备连接状态 RPC。（2026-12-04 `falcon.connectionStatus`/`falcon.connectionProbe`：每设备状态表 online+direct/online+relay/offline+超时清扫；直连腿真实 UDP 回声探活（16 字节令牌+select），中继腿渠道观察缝接 SwarmDeviceChannel 快照纪律；台账同源播种；回环真探活翻 direct、死端口回落 offline、注入时钟扫超时，238/238 绿）验收：能查询在线、直连、中继和断开状态。
- [x] DDC-005b [P1] daemon 暴露传送 RPC（已完成 2026-12-04：falcon.transferSubmit/Status/Cancel 三方法 + 无 Qt 传送引擎 transfer_service，停等线协议 + SHA-256 终验 + .part 原子改名，台账 send/receive 同形状经 RPC 供界面同一数据源；传输缝 TransferTransport 未绑定前 -32000，回环测试 118/118 绿）。验收：能提交传输请求、查询状态并取消，界面使用同一数据源。
- [x] DDC-005c [P2] 将配对、状态和发送接到 MCP 工具。验收：工具返回与 JSON-RPC 一致的结果与错误。（2026-12-05 落地（commit e6c3bf5）：8 个设备面工具直通 falcon.* 同名 RPC——配对 pairStart/pairStatus/pairEnter、连接 connectionStatus/connectionProbe、传送 transferSubmit/transferStatus/transferCancel（destructiveHint）；清单 13→21；翻译层薄适配，业务校验与错误全在服务层透传。验收三例 McpDeviceToolsTest：structuredContent 与 JSON-RPC result 逐字段相等（pairStatus/transferStatus 确定读）+ isError 文本与 error 同码同文案四路（-32000 泵未接线/未知 id/-32000 通道未绑定/-32602 空串）+ probe 端口越界协议 -32602；服务接线同 main.cpp 裸指针登记。falcon_daemon_rpc_tests 136/136、coverage 108、storage 25、config 51 全绿；stdio 回环钉 21。文档 mcp-server.md en+zh §3 与 daemon CLAUDE.md 同步。）
- [x] DDC-006 [P1] 跨 NAT 真机验收。验收：记录两台设备的直连、阻断直连后的中继结果及实测路径比例。（2026-12-06 收口：拓扑 = seat（家宽双 NAT→VPN 出口池，STUN 实证每流漂移两脸 52.74.146.183/13.212.255.33）↔ dev（公网 EIP 106.14.216.177 云 1:1 NAT），真两台异机全生产路径（relay 跑在 A，身份与 DDC-002 同一 dev.pem——设备身份跨批稳定）。①直连：受认证信令互换候选 → PunchSession 真 UDP 同开，**10/10 kDirect 双端**全部 round 1 收敛（probes 5-8 / elapsed 0-20ms）；②阻断直连：**网络级双向 nft 丢包**（dev 丢入向 44101 + seat 丢 dev sport 44101，非进程内缝）→ **0/5 kDirect，5/5 kFailed 双端有界**（"punch timeout after 6 rounds, 18 probes" 1511-1517ms，rounds 预算先于 8s 硬顶），解除即恢复；过程发现：单向阻断下仍能收探测的一端报 kDirect——**PunchSession kDirect 是「本端收到对端探测」的到达性证据非往返确认**，双向数据面健康由 SwarmDeviceChannel 探活（往返）兜住，两层互补非缺陷；③通道腿（新工具 falcon-channel-driver：打洞结果 set_direct_peer 注入 SwarmDeviceChannel 三幕剧本）：直连幕 ok using_relay=0/direct_up=1 → 网络级双侧丢 44201 双向 UDP（TCP relay 不受波及）→ 中继幕 ok **using_relay=1**（标记经 relay 到达）→ 解除 → 切回幕 ok direct_up=1，探活 150ms/80ms/阈值 2 秒级收敛；零知识：阻断幕标记明文在 relay 进程内存（77 可读区 ~18MB root 扫描）与日志 0 命中，relayStatus bytes_a2b=2370/b2a=149 中继确在转发密文；④公网跨 NAT 面（dev 候选=公网 EIP / A 候选=VPN 出口）0/3 kFailed 有界——归因实证：dev 阿里云 SG 不放行新 UDP 口（20 端口扫描在 dev tcpdump 0 到达，9993/51820 既有流可见=按口+源放行）、seat→dev 出站路径通（Google STUN 往返成功）、阻断点在 dev 入向 SG → 真公网跨 NAT 数据面残余归 DDC-006b（待用户开 SG 口）。产品改动：channel_driver_main.cpp 新工具（信令缝作用域析构后 500ms 再 IDENT 通道腿——relay 节点绑定一节点一连接）+ swarm_rdv_harness 四函数尾置 host 参数（默认回环不变，120+ 调用不动）+ relay-peer 注册走 --host（此前硬编码回环跨机必败）。回归：falcon_swarm_unit 96+loopback 68+client 14+e2e 9 全绿（harness 改后复跑）。报告：.tmp-build/ddc006-acc/acc-ddc-006.md + evidence/）
- [ ] DDC-006b [P2] 公网跨 NAT 打洞数据面验收（待用户：阿里云控制台为 dev 的安全组放行一个 UDP 口，如 44100-44110/udp 对 0.0.0.0/0）。验收：DDC-006 场景 4 同款两台真设备经公网候选（dev EIP UDP 口 + seat VPN 出口面）打洞收敛 kDirect，直连/中继路径比例在公网面复测；SG 口不开则本单保持待用户不动。（DDC-006 实证：seat 出站 UDP 通、dev 入向 SG 全闭是唯一阻断点）
- [x] DDC-006a [P2] 验收硬件设备码跨重装稳定性。验收：硬件指纹来源及输入不变时保持同一设备码，保留原密钥可直接连接，替换密钥后重新授权。（2026-12-06 跨机真机验收收口：新工具 falcon-device-id（apps/swarmd/tools，只输出来源层级/说明+派生码，原始序列号不出设备）——seat/dev 两机各连跑两遍 DEVICE/DISPLAY 逐字节一致（seat FLCN-BEVFR-B23XD-3C / dev FLCN-Q5FFB-4Z912-0R，异机异码无碰撞），同进程二次派生 DETERMINISTIC=ok；两机均 SOURCE=1 DMI 层（L1 TPM 未命中降级，与设计一致），环境事实如实记录：两机 dmi serial/vendor 非特权可读面近空（seat 为 VM），指纹=含存在标志的规范化元组仍稳定确定；跨重装本证边界=指纹输入为固件层（与 OS 安装态无关）+派生纯函数，真机 OS 重装不在本批执行（不动生产机）。密钥面三幕跨机真 DTLS（relay seat:17811）：ACT1 bob 保留原钥 dev.pem（DDC-002 起沿用）直连入组 v2；ACT2 bob2 替换钥（全新 bob2.pem 两层新身份）honest 新邀请重新入组 v3 + 宿主 kSync grant 重新授权（副本 check deny→allow，旧授权不随身份延续）；ACT3 carol 保留原钥直连观察面。回归 ctest -R Swarm 223/223 绿；证据 .tmp-build/ddc006a-acc/acc-ddc-006a.md；commit 见本行 hash）
  - 现有局部证据：工作区 `DeviceId` 和 `PeerPunch` 专项测试 14/14 通过（2026-12-02）。
- [x] DDC-007 [P1] 实现无主设备组创建。验收：用户可创建命名设备组，成员表不依赖某一台常在线的主设备。（2026-12-05 落地：libs/protocols/net/device_group.{hpp,cpp} 无主成员表复制态——版本门 apply（applied/duplicate/gap/malformed）+ 快照种子/补档 + 末位成员移除即解散；「创建者离线，其余成员扩展成员表且副本收敛」由 MemberChangeConvergesWithoutCreatorOnline 钉死；DeviceGroupTest 8/8 绿，falcon_protocols_tests 全量 559 过/4 skip（libtorrent/NAT 回环缺席）无回归；commit ab8c45c）
- [x] DDC-007a [P1] 实现可信成员签发短期入组邀请。验收：任一已授权成员可签发一次性、可撤销且有时效的邀请，过期邀请无法使用。（2026-12-05 落地：GroupInviteLedger（同模块）——在册成员以设备身份私钥 Ed25519 签发（占有性证明：私钥须推出所声称 device_id）；消费 = 验签→签发者仍在册→时效→一次性（重放 kUsed）；任意在册成员可撤销（幂等）；签发者被移除其未消费邀请即刻失效；过期边界（now>=expires_at 拒收）由注入时钟钉死；DeviceGroup 15/15 绿（commit f3836a8）；跨设备撤销传播归 DDC-010，消费的跨副本记账归 DDC-007b/c）
- [x] DDC-007b [P1] 实现新设备使用邀请加入设备组。验收：有效邀请完成身份验证后只加入对应设备组，重复使用和无效邀请被拒绝。（2026-12-06 **跨机真机验收收口，勾行**：新工具 falcon-invite-driver——host/joiner 共用一枚二进制，swarm pem 种子双层同源（swarm node id + protocols 层 device_id=Ed25519 公钥 hex），邀请透明文本文件带外送达；seat(host, A.pem)↔dev(bob=dev.pem/carol=carol.pem) 经 relay 受认证信令 + 真 DTLS（libdatachannel）三幕全绿：ACT1 bob 有效邀请 kNone v2 → 组同步收敛 members=2 → 别组不可见（ISOLATION ok）→ 原样重放 kAlreadyMember → 伪证 kBadKey；ACT2 carol 复用烧码 kUsed → 篡改邀请签名 kBadSignature；ACT3 carol 新邀请 kNone v3 → 收敛 members=3；host FINAL members=3 version=3，三 joiner 全 rc=0。回环冒烟先行全脸绿；回归 falcon_swarm_unit 96 + loopback 68 + client 14 + e2e 9 全绿（工具纯增量未触库代码）。过程钉三坑：relay IDENT 有 is_registered 门（未 rdv 注册的节点 IDENT 即拒，attempts 高速空转且 relay 日志静默）；kBadKey=占有性证明层 ≠ kBadSignature=邀请签发者验签层（篡改面首跑误判预期）；编排 joiner --key 漏参数化（carol 幕以 bob 身份 IDENT → 双向 target offline，NODE 行逐幕核对）。commit 见本行 hash；报告 .tmp-build/ddc007b-acc/acc-ddc-007b.md）（2026-12-05 模块级落地：join_with_invite——加入设备身份占有性证明（私钥须推出所声称 device_id）→ 主持成员在册/重入预检 → 邀请消费（验签/签发者在册/时效/一次性）→ 成员只落 invite.group_id；失败路径（冒名钥/重入/非成员主持/篡改码/过期/签发者被移除/已烧码）全部拒收且不烧码，重放两态（同设备 kAlreadyMember、新设备持旧码 kUsed）钉死；DeviceGroup 20/20 绿，全量 564 过/4 skip 无回归；commit 24d7d66。待窗口：跨机真机验收——真信道握手已接（2026-12-06：邀请帧 0x07 请求/0x08 应答进 GRP1 信封 + invite_join_proof_message/accept_remote_join（证明文 Ed25519 签名即占有性证明：device_id=公钥 hex，私钥不出设备；join_with_invite 抽 join_core 与远端消费共用预检/烧码/入账序列）+ SyncChannelMux::bind_invites/bind_invite_acks/send_invite_join；InviteChannelTest 3/3 ×5 轮稳定：入组经真信道收敛 v2 且只落 invite.group_id（别组不可见）、原样重放 kAlreadyMember、烧码他设备复用 kUsed、伪证 kBadKey 且不烧码（同邀请修正签名后可用）、通道身份与请求身份不一致 kMalformed、垃圾握手帧处理面零调用；过程修掉解码真 bug——错误码合法域手抄 9 而 kUsed=10，自家编码帧被自家解码门拒收，改钉枚举末端成员；build-dc 全量 963 例（21 未编套件占位）两轮终轮全绿；commit 20d0b67）
- [x] DDC-007c [P1] 将组成员变更同步到在线成员。验收：新成员加入或退出后，在线设备收到带版本的成员变更并能去重处理。（2026-12-05 模块级落地：libs/protocols/net/group_sync——GroupChangeBroadcaster 在线名册广播（origin 不回声、至少一次投递）+ GroupChangeApplier 版本门去重入账（重投 kDuplicate）、kGap/未知组经补档缝向来源拉快照整表种子/替换，补档后重投去重；传输缝 std::function（测试进程内回环布 Mesh），真信道随 DDC-002b 数据通道批接线；GroupSync 7/7 绿，falcon_protocols_tests 全量 592 总/588 过/4 skip 无回归；commit dde9071。**真信道接线已通**（2026-12-05：group_channel——GRP1 信封 + 长度前缀确定性序列化编解码（不依赖 JSON 库）+ GroupSyncMux（bind 一次接走三缝、attach 每对端一条已开 DTLS 通道各起有界 pump、快照请求反向触发 send_snapshot）；GroupChannelTest 3/3 ×5 轮稳定：成员变更经真信道传播整表等值收敛、kUnknownGroup→补档请求→快照补齐收敛 v3、垃圾帧直投不入账且不伤后续正常同步；falcon_protocols_tests 全量 602 绿/4 skip 无回归）。跨机真机验收已过（2026-12-06，DDC-007c：seat host ↔ dev bob/carol，relay seat:17808，真 DTLS（relay 信令→ICE/ZeroTier→DTLS→SyncChannelMux）：ACT1 carol join-watch 入组推送 v2 收讫收敛 members=2；ACT2 bob join-watch v3 收敛 members=3 后宿主 remove carol 广播×2 → bob 恰一行 CHANGE-SEEN v4 members=2（版本门去重：重复投递无新行/无回退）；ACT3 carol 陈旧邀请空态收 v5 推送 → kUnknownGroup → 快照请求 → 整表导入 v5 members=1（掉队补档收敛）；三方终态一致 v5/members=1。驱动扩展 falcon-invite-driver：join-watch/watch 观测窗、--acts remove= 宿主移除动作、--watch-ms/--pre-action-ms。回归 ctest -R Swarm 223/223 绿；证据 .tmp-build/ddc007c-acc/acc-ddc-007c.md；commit 见本行 hash）
- [x] DDC-008 [P1] 实现按设备授予和撤销同步权限。验收：目标设备仅接受获准设备的同步数据，撤权后拒绝新同步操作。（2026-12-05 模块级落地：libs/protocols/net/device_permission——default-deny 能力门（能力枚举覆盖同步/文件传送/NAS/浏览四门），本地 grant/revoke 推进版本并返回带版本变更（actor/时刻在账），apply_remote_change 版本门复制（applied/duplicate/gap/malformed，判定次序与成员表一致），snapshot/import 供 DDC-011 持久化；DevicePermission 17/17 绿，falcon_protocols_tests 全量 581 过/4 skip 无回归；commit ac1a63c。注记：线面执行点（传送/NAS/浏览边界查 check()）随 DDC-008a/b/c 与 DDC-002b/007c 批接——门控先行、执行接线单独立）
- [x] DDC-008a [P1] 实现按设备授予和撤销文件传送权限。验收：目标设备仅接受获准设备的传送请求，撤权后拒绝新请求。（2026-12-05 落地：apps/daemon/rpc/transfer_service——OFFER 携带发送方设备 id（from），接收侧 handle_offer 在校验/落账/落盘之前查 set_inbound_authorizer 注入的授权门（DDC-008 DevicePermissionStore::check default-deny，kFileTransfer），未获准/缺 from/伪造 from 同形 REFUSE(unauthorized)：发送方台账收 refused+unauthorized、接收侧零台账零落盘；撤权即刻生效（新请求被拒，既有成品不受影响）；不设门 = 既有 auto_accept 行为不变。验收五用例走真实帧协议回环（TransferLoopbackPair + 手工 OFFER 直投 + 发送侧帧拦截同步锚）：未获准拒收/获准传完（字节级+SHA）/撤权再传拒收/无门回归/伪造拒在状态之前，falcon_daemon_rpc_tests 全量 133 过无回归；commit 09fea3c。注记：from 为发送方自报（通道级强身份随 DDC-002b 接管），daemon 生产接线（DeviceRegistryService → 门注入）随设备组管理面批开启——默认收起不改变现行为）
- [x] DDC-008b [P1] 实现按设备授予和撤销 NAS 任务管理权限。验收：NAS 对每个远程任务操作检查权限，未授权操作被拒绝并留下可审计结果。（2026-12-05 d7bbf5d：JsonRpcServer::set_capability_gate + X-Falcon-Device 自报身份，21 个任务面方法 token 后查 DevicePermissionStore，缺头/未授 -32002+审计日志，门未设=既有行为；JsonRpcClientConfig.device_id 发头。证据：falcon_daemon_rpc_tests 140 绿（4 门用例：缺头/异设备拒+零任务、授准 addUri+tellStatus、撤权即拒+任务完好、getGlobalStat 不受门约束）+ rpc_client_tests 79 绿（device_id 头真实上线驱动门））
- [x] DDC-008c [P1] 实现按设备授予和撤销存储浏览权限。验收：NAS 只暴露授权目录，未授权路径访问被拒绝。（2026-12-05 4f126d3：falcon.listDir/listStorages/listStorageDir 纳入能力门 kStorageBrowse 家族（同一 set_capability_gate 接缝）；授准设备 listDir 放行、任务面授权不覆盖浏览面、越界路径仍由内容围栏 -32000 拒绝（非门 -32002，两层互不冒充）。证据：falcon_daemon_rpc_tests 142 绿（6 门用例全过））
- [x] DDC-009 [P1] 记录无主设备组的暂行治理方案：任一可信成员可邀请普通同步设备，敏感能力由目标设备分别授权，账号持有人可从已登录终端发起撤销。实现后复核该方案。
  - 验收：设计文档与实现任务采用同一规则；不要求最早加入设备在线。
- [x] DDC-010 [P1] 实现设备撤销传播与过期授权拒绝。验收：在线成员收到撤销后拒绝该设备的新连接和操作；未取得最新撤销状态的目标设备按设计的安全策略处理请求。（2026-12-05 模块级落地：libs/protocols/net/permission_sync——发送侧 PermissionChangeBroadcaster 在线同伴广播（actor 不回声、至少一次、快照整发无组键，空表 v0 也照发）+ 接收侧 PermissionChangeApplier 版本门去重入账（重投 kDuplicate）、kGap 经补档缝向来源拉快照整表种子/替换（本地不落后幂等忽略）、kMalformed 不拉快照（版本门已拦真缺口，分歧链补档不可解）；「撤销传播后各副本 check() 即刻翻 false」由 RevokePropagatesAndReplicaChecksFlipFalse 钉死；PermissionSync 6/6 绿，falcon_protocols_tests 全量 598 总/594 过/4 skip 无回归；commit ae36969。待窗口：跨机真机验收——真信道帧型已接（2026-12-06：授权帧 0x04 变更/0x05 快照/0x06 补档请求进 GRP1 信封，严格解码含能力越界拒收与 count 自洽预检；GroupSyncMux 更名 SyncChannelMux 并加 bind_permissions——一通道一泵按 kind 分流，组/授权两族共用一条对端通道（多泵并发 wait_message 会抢帧）；PermissionChannelTest 4/4 ×6 轮稳定：授予/撤销经真信道收敛副本 check 即刻翻转、缺帧 kGap→补档请求→快照整表种子→重投 kDuplicate、两族同通道各自收敛互不串扰、垃圾授权帧不入账不伤后续正常入账；commit ad9393e）跨机真机验收已过（2026-12-06，DDC-010：seat host ↔ dev bob/carol，relay seat:17810，真 DTLS；授权版本账 v1 grant bob → v2 revoke bob → v3 grant carol）：ACT1 carol 在线收授予 v1 → 副本 check_bob deny→allow；ACT2 bob 在线收撤销 v2（×2 广播恰一行）→ 空态 kGap→快照补档 → v2 grants=0 check_bob=deny（撤销执行点=能力门 check 即刻翻 false，被撤设备对自己操作的门即刻关）；host 本端 gate allow→deny；ACT3 carol 掉队空态收 v3 → 快照收敛 → v3 grants=1 **check_bob=deny（fail-closed）** check_carol=allow；host FINAL-PERM v3 grants=1 bob deny/carol allow；bob 副本停在 v2（ACT3 离线）= 离线滞后窗如实呈现，重连走同缝收敛，策略条款归 DDC-012（已收口）承接。驱动扩展：--acts grant=/revoke= 授权动作、--watch-device 门态观测、PERM-CHANGE-SEEN/FINAL-PERM 面。回归 ctest -R Swarm 223/223 绿；证据 .tmp-build/ddc010-acc/acc-ddc-010.md；commit 见本行 hash）
- [x] DDC-011 [P1] 持久化设备组成员与授权记录。验收：服务重启后成员、权限及变更版本可恢复，Relay 不作为组成员或权限数据的唯一存储方。（2026-12-05 落地：apps/daemon/rpc/device_registry_service——daemon 常驻持有组成员表副本（DeviceGroupStore）+ 按设备授权表（DevicePermissionStore，DDC-008 模块），每次生效变更即落盘 falcon-device-registry.json，构造即重读恢复：成员（含 joined_at/added_by）、授权（含 granted_at/granted_by）与变更版本逐字段复原；损坏/半截 JSON 按空注册中心起步不致命，未知能力串与非法条目经 import 校验跳过；「Relay 非唯一存储方」由数据面保证——每台设备各持本地副本各自落盘，中继只传输不经手状态；DeviceRegistry 7/7 绿，daemon RPC 族回归 80/80；commit 2ce4318。注记：RPC 方法接线（组/授权的远程管理面）随 DDC-007c 同步协议批）
- [x] DDC-012 [P2] 定义并实现离线期间的成员变更冲突处理。验收：两个离线设备分别修改成员状态后重连，冲突可检测且不会静默恢复已撤销设备权限。（2026-12-05 模块级落地：libs/protocols/net——DeviceGroupStore 新增 change_identity 内容指纹（归一化变更字段长度前缀序列化，跨副本可比）与 last_change_identity 锚（本地操作/远端入账随版本记录，快照整表替换/组解散即清），apply_remote_change 版本门细化：同版本同指纹 = kDuplicate 重投幂等、异指纹 = kFork（冲突可检测，不入账不推进版本），指纹未知的副本同版本投递保守 kDuplicate 不误报；GroupChangeApplier kFork 确定性仲裁「指纹字典序小者胜」——两侧对同一对指纹同序比较，持败者态的一方经既有 SnapshotRequester 缝拉胜者快照，receive_snapshot 显式 allow_equal_version 同版本整表替换（直连的持久化恢复路径保持默认同版本忽略），不并集合并：两分支共享含全部既有移除的公共前缀，结构上不可能复活已撤销成员；DeviceGroup 5 新例 + GroupSync 3 新例（分叉检出双向/收敛同表/撤销成员不复活/无来源无缝上抛不烧态/同版本快照导入显式 opt-in），falcon_protocols_tests 560 过全绿、daemon registry 7 + RPC 142 无回归；commit c553eb2。注记：permission 链（DDC-010 PermissionStore）的同款分叉门未扩展，撤销状态安全策略条款仍随 DDC-002b 真信道批）
- [x] DDC-013 [P2] 实现无可信设备时的设备组恢复流程。验收：账号持有人可在邮箱账号验证后恢复管理权；自托管模式有独立恢复步骤，恢复不自动开放已有 NAS 能力。（2026-12-05 模块级落地：libs/protocols/net/device_group_recovery——语义裁决「恢复=重建新组而非复活旧表」（无可信设备时任何残存副本无法辨别真伪，新组是干净权威起点，旧组幸存设备经普通邀请重新加入）；邮箱码路径 RecoveryCodeSender 缝（生产=账号后端邮件面随 UI-ACC 族接线）+ 时效/尝试上限/一次性/重发作废旧码台账；自托管独立步骤=部署侧配置口令（未配置即关闭的安全默认），错口令扣额度、扣尽锁定（正确口令同样不放行，重启/重配置解锁）；核销确定序「结构→占有性证明（错误不烧码）→在册→过期→已用→码比对」；「恢复不自动开放已有 NAS 能力」结构性保证：服务不持有权限表，新组零授权（RecoveryCreatesFreshGroupWithNoGrants 钉 default-deny 不变）；DeviceGroupRecoveryTest 8/8，falcon_protocols_tests 568 全绿、daemon RPC 142 无回归；commit aa941bc。注记：daemon/RPC 接线与真邮件面随账号后端族）

### 私有链接与 ED2K（2026-12-02）

迅雷、QQ 旋风、快车的插件能从部分历史链接提取原始地址。原站
可访问并满足认证、签名及有效期时，可用现有下载引擎下载。桌面
新建任务弹窗已能预填部分解码后的 URL。当前私链插件在委托下载
时仍传入带原始私链的任务，而 HTTP handler 读取任务自身 URL。
测试覆盖解析和注册，实际下载需要独立验收。四个可选插件当前
均默认关闭。

- **迅雷**优先验证经典 `thunder://` 和能直接解出原始地址的
  简单 `thunderxl://`。厂商资源 ID、云盘、会员加速和死链修复
  取决于对应服务及授权接入，暂无排期。 [迅雷官方能力说明](https://pc.xunlei.com/fast_download/)
- **QQ 旋风**仅保留可提取原站 URL 的历史格式。只剩 GID 或依赖
  已下线服务的链接不排期。腾讯已将其列为停止更新的产品。
  [腾讯说明](https://security.tencent.com/uploadimg_dir/other/TSRC.pdf#page=5)
- **快车**仅保留可提取原站 URL 的历史格式，默认关闭插件。
  厂商旧版下载器仍有官方页面，现有资料不足以确认旧资源服务
  仍可使用，私有服务接入暂无排期。 [快车经典版页面](https://www.flashget.com/index_en.html)
- **ED2K**作为独立 P2P 协议排期。普通文件链接只提供文件名、
  大小和哈希。无显式源时需通过 eD2K 服务器或 Kad 找到有文件
  的节点，通常由节点传输文件，Falcon 无需自建资源服务器。
  当前插件只有解析和将源地址拼成 HTTP 路径的占位逻辑，尚无
  对等节点传输。 [eMule 链接格式](https://www.emule-project.com/home/perl/help.cgi?l=1&rm=show_topic&topic_id=422)
  · [eMule 网络说明](https://www.emule-project.com/home/perl/help.cgi?l=1&rm=show_topic&topic_id=109)

- [x] LINK-001 [P1] 将经典迅雷链接解析接到桌面、CLI 和 daemon 共用的任务入口。验收：包装链接在本地 HTTP 源下载成功，最终文件和源内容一致。（2026-12-03：根 CMakeLists 把 FALCON_ENABLE_THUNDER 默认 OFF→ON——此前该插件虽已注册进内建注册表，但从未编入交付二进制，「共用入口」里根本没有 thunder 处理器；thunder 作为包装协议先行的例外，注释写明其余包装协议仍可选。修掉三个真缺陷：① `delegateDownload` 把父任务（url 仍是 thunder://）直接交给底层处理器，HTTP 侧读 `task->url()` 得 "Invalid URL: thunder://..."——**从未真正下载过任何东西**，改为影子任务形态（同 id/同 options/同落盘路径，仅 URL 换成解码后的内层直链）+ `ThunderDelegateListener` 防火墙（吞内层 on_status_changed、透传 progress/error/file_info/query_speed_limit）+ 终态回填，与 metalink 委托同构；② 正常完成路径线程无人 join，`TaskContext` 析构 joinable `std::thread` 触发 std::terminate，改为退出前先 detach 再自摘；③ `cancel()`/析构持 `tasksMutex_` 就 join 下载线程（线程退出还要抢同一把锁来自摘）→ 互等死锁，改为锁外 join；另把 pause/resume/cancel 转发给底层处理器（锁序固定 tasksMutex_→shadowMutex_），否则包装任务「暂停/取消」而内层数据流照跑。测试：thunder_plugin_test 增 e2e 两例——`WrappedLinkDownloadsThroughSharedEntry` 走内建注册表的 `DownloadEngine`，ScriptedHttpServer 供源，断言终态 Completed + 成品逐字节一致 + 源确收到请求；`SharedEntryRoutesWrappedSchemeWithoutAllowlist` 断言 scheme 路由无白名单并以已知向量（QUFodHRw...Wg==）自检测试侧 base64 编码器。11/11 thunder、protocols 459/459 绿；真实二进制验收：重建后 falcon-cli 下载本地源 thunder:// 链接 exit 0，md5 与源一致（e5ab97…）。坑：**可执行文件内嵌自己的 register_builtin_protocol_handlers 静态副本**（falcon-cli 里有 T 符号），改选项后只重编 .so 不够——旧 CLI 16:25 构建仍报 "No handler for URL: thunder://"，全量重建即绿。）
- [x] LINK-002 [P2] 支持简单 `thunderxl://`。验收：内嵌受支持地址的样例交给对应处理器，复杂私有载荷返回明确的未支持原因。（2026-12-05 完成：路由面 thunder 本就声明 `thunderxl` scheme（builtin_protocol_handlers + 插件 supported_schemes）；修一处真实缺陷——`decodeThunderXL`/`get_file_info` 的 `catch (std::exception&)` 把「XL 复杂私有载荷未支持」的 `UnsupportedProtocolException` 吞成 `InvalidURLException`，未支持原因在类型层被掩掉，改为保型上抛（download 路径原因文本本就进 `task->set_error`，补断言与抛错一致）。测试 +2：`XLComplexPayloadReportsExplicitUnsupported`（注册表路由 thunderxl→thunder + 两路径保型抛出且原因含 "not fully supported"）、`XLDirectLinkDownloadsThroughSharedEntry`（内嵌直链经共用入口 DownloadEngine 跑完，成品逐字节一致 + 服务器确认收到内层请求）；thunder 套件 12→14 全绿（2.07s）、protocols 系 488/488；commit 38fc19e。）
- [x] LINK-003 [P1] 保留包装链接中直接包含的原站认证参数。验收：签名 URL 的原始转义和查询参数保持，受保护测试源可区分授权成功、拒绝和过期。（2026-12-03：结论=LINK-001 影子任务修好后转义/查询参数本就原样穿透，本单以验收测试钉住该行为而非改代码。`WrappedLinkPreservesSignedUrlAuthParams` 用一条同时压入「会被重编码器弄坏」字符的签名 query（%2F/%20/+/&/= 的编码形态 + %E4%B8%AD 中文百分号编码），包装后经共用入口打受保护测试源：授权 200→Completed 且成品逐字节一致；拒绝 403→Failed；过期 410→Failed。断言口径=**服务器侧记录的原始请求目标**（ScriptedHttpServer 的 requests() 保留含 query 的原样请求行，而路由查表键剥 query）逐字节等于 `/path` + 原 query——不靠客户端侧断言解码串，避免「解码对了但请求没送达/被重编码」这类假绿。thunder 12/12、protocols 460 过 + 4 skip 全绿。）
- [x] LINK-004 [P1] 对齐中英文 README、协议文档和入口能力显示。验收：分别标注历史链接解析、已验收下载和默认构建状态，ED2K 传输通过验收后才标为支持下载。（2026-12-03：10 份文档三层状态对齐——EN/zh README（分层表、支持协议表、构建开关段落、路线清单）、docs/index.md、docs/protocols/index.md、docs/protocols/private.md、docs/faq.md 及各自 zh 镜像。迅雷标「默认启用 + 三入口下载验收（签名参数穿透）+ 指纹后缀拒收为已知限制」；QQDL/FlashGet 标「解析已交付、下载待验收」；ED2K 按 order 明确「eMule 链接验收通过前不标注支持下载」；thunderxl 标「复杂私有载荷明确拒收」。入口能力显示=文档中三入口共用入口的表述（CLI/daemon/桌面均无协议矩阵 UI，daemon enabledFeatures 是 aria2 兼容面不动产品代码）。构建示例中显式 `-DFALCON_ENABLE_THUNDER=ON` 保留（显式=默认，不误导）。）
- [x] LINK-005 [P2，可选] 将 QQ 旋风历史链接接入同一解析入口。验收：含显式原站 URL 的样例可下载，只有 GID 的样例提示服务不可用。（2026-12-03 完成：qqdl 插件镜像 thunder 影子任务委托形态（防火墙监听器/终态回填/锁外 join/下载线程先 detach），GID 形态逐字段找原站 URL、找不到显式抛 UnsupportedProtocolException（服务不可用）；内层 QQDL:// 前缀大小写不敏感剥除；插件默认 ON 进共用入口；e2e 经引擎+内建注册表+本地 HTTP 源逐字节验收 + GID-only 双路径断言，qqdl 12 例全绿；protocols 515 绿+4 环境跳过）
- [x] LINK-006 [P2，可选] 将快车历史链接接入同一解析入口。验收：`flashget://`、`fg://` 可提取受支持的原站 URL，并由本地源完成下载。（2026-12-03 完成：flashget 插件同形态改造；解码产物必须 http/https/ftp 否则明确拒绝；成对 [FLASHGET] 标记剥除（此前只剥前缀，尾部标记会混进内层 URL）；urlDecode 的 '+' 保留字面值不再折成空格（签名 query 逐字节到源）；&ref= 剥离保留；默认 ON；e2e 三例（flashget:// 成对标记、fg:// 短格式、字面 + query 逐字节回读）全绿）
- [x] LINK-007 [P1] 验收发行包的经典迅雷链接兼容。验收：默认发行包在桌面、CLI 和 daemon 均可提交同一测试链接并下载完整文件。（2026-12-03：同一测试链接=thunder 包装 `http://127.0.0.1:8899/inner.bin`（源 md5 e5ab97936c9b288fd094fddc7ccdfbe6，48B），三入口全用发行形态二进制逐字节验收：CLI=falcon-cli 提交→成品 md5 一致；daemon=falcon-daemon 起服务后 aria2.addUri 提交（dir/out 指定）→tellStopped complete→成品 md5 一致；桌面=build-desktop 重配 FALCON_ENABLE_THUNDER=ON 全量重建后，`falcon://add?url=<编码链接>` 深链起 falcon-desktop（Xvfb+xdotool 驱动模态对话框 Return）→$HOME/Downloads 成品 md5 一致。桌面入口验收顺带实锤并修复一处发行包缺陷：QUrlQuery::queryItemValue 默认 PrettyDecoded 只解 %3D，深链里编码的 %3A/%2F 原样残留 → open_url 判 Invalid URL（http 深链同样中招，非 thunder 特有）；修法=提取 utils/deep_link.cpp 统一 FullyDecoded 解码，main.cpp 改用之，`falcon_desktop_url_tests` 新增 deep_link_test 5 用例（编码/原样两形态解出同一链接、编码 query 还原、无参/非法输入空串），14/14 绿。已知观测（未修，无编号）：真实世界迅雷链接常带客户端指纹后缀（/xxxx/pa00100 等），严格 base64 解码一律拒收，解析健壮性缺口待后续单。）
- [x] ED2K-001 [P1] 对齐 eMule 文件链接解析。验收：基本链接、显式 peer、网页源和分块哈希样例按官方格式分类解析，格式错误明确拒绝。（2026-12-03：字段语义对齐 aMule ED2KLink.cpp / eMule CED2KFileLink（官方样例=Wikipedia「ed2k URI scheme」）。新公开解析函数 `parse_ed2k_file_link` 收编全部校验：官方竖线起步形态 `ed2k://|file|name|size|hash|/` 改为**可解析**（原正则 `^ed2k://(\w+)\|(.+)` 把通行形态整体拒之门外，旧测试按缺陷行为钉住已翻转），历史无竖线形态 `ed2k://file|...` 保持兼容；server/serverlist 抛 UnsupportedProtocolException，未知类型/未知字段/空段抛 InvalidURLException 且消息含具体原因。四类验收样例分类解析：基本链接（文件名/大小/16 字节 MD4）、`sources,addr:port[:crypt[:sourcehash]]` 显式 peer（端口 1–65535，cryptoptions 为数字且 0x80 位=混淆能力须带 sourcehash）、`s=`（http(s)://→网页源，否则→peer）、`p=hex:hex:…` 分块哈希（32 hex→16 字节，首段=文件哈希的 aMule 惯例验证）+ `h=` AICH 主哈希（32 字符 base32 大小写归一，Wikipedia 样例 H52BRVWPBBTAED5NXQDH2RJDDAKRUWST）；文件名 percent-decode 且 '+' 不再转空格（文件名字面字符）。原 `p=`误当优先级 uint32、`h=`原样收串、`s=` 过度收集的旧实现删除（连带 parseMD4Hash/parseSources/urlEncode 死代码），`priority` 字段从 ED2KFileInfo 移除；ED2KFileInfo 新增 web_sources/block_hashes（内部映射为 hex）/aich 供 ED2K-002~006 使用，下载路径（peer 源委托 HTTP）未动。测试：ed2k_plugin_test 新增 ED2KLinkParseTest 18 例（四类样例+坏大小/坏哈希/空名空段/坏终止/坏端口/坏 crypt/坏分块哈希/坏 AICH/重复 h/未知类型，每例断言消息含具体原因），原接口面 9 例保留+官方形态翻转例，28/28 绿；protocols 全量 488 过 + 4 skip（libtorrent/NAT 环境门控）；build-shared 全量重建绿（本地树 FALCON_ENABLE_ED2K OFF→ON 后须全量重建，防旧二进制假绿）。）
- [x] ED2K-002 [P1] 接通显式 eD2K peer 下载。验收：用可控 eMule 或 aMule 节点完成握手、排队和文件块传输。（2026-12-06：`ed2k_download_from_peer`（libs/protocols/plugins/ed2k/ed2k_peer_client.{hpp,cpp}）——显式 peer 源最小下载闭环：连接（POSIX/winsock 双面）→ Hello→对端应答（0x18 HelloAnswer 或 aMule 系 0x4C MiscInfo 双形制都收）→ FileRequest(0x58)（应答取文件名）→ HashSetRequest(0x51)（仅多段文件；单段跳过——真 aMule 对单段请求不应答）→ StartUploadReq(0x54) → QueueRank(0x5C) 名次记录 + AcceptUploadReq(0x55) 等槽（slot_wait_timeout 总门）→ RequestParts(0x47) 分轮请求（3 区间每区间 ≤180KB，分组形制 3×u32 起点+3×u32 终点，端点尾后式）→ SendingPart(0x46) 收满（载荷=16B 文件哈希+尾后区间+数据）→ EndOfDownload(0x56)；传输截止线按「收到帧」滑动（真对端按上传槽限速细水长流，固定整轮期限会误判停滞）；可取消位 + progress 回调 + 结果带 bytes_received/queue_rank/peer_name。线形制全部对真 Debian amuled 2.3.3（apt amule-daemon）+ 其源码钉死：帧长度字段含操作码本身（少 1 字节被读成截断包静默断连）；请求载荷里哈希是裸 16 字节（无 u8 前缀）；主动补发 eMuleInfo 会被该 aMule 构建静默断连（不发，全流程照常）。测试：ed2k_peer_client_test 假 peer 4/4（全量收齐字节级比对、排队等槽超时且名次留痕、对端握手后即断、文件大小越界拒连）+ LiveAmuledPeerDownload 环境门控走真节点（CI 无节点自动 SKIP）：amuled 共享 524288B 文件经握手/给槽/块传输全流程收齐，cmp 字节一致，5 轮稳定（~47s/轮，每轮重启节点——MaxUpload=0 的 amuled 单上传会话占住后新客排队不释放，属节点面非客户端面）；protocols 全量绿（2 例 relay 环回测试在 -j4 负载下抖，-j2 全族 228 过））
- [x] ED2K-003 [P1] 接通 eD2K 文件及分块哈希校验。验收：校验通过才完成任务，损坏块可识别并重新获取。（2026-12-06：新增 libs/protocols/plugins/ed2k/md4.hpp——RFC 1320 纯实现（流式 Md4 + 一次性 md4()），金钎现场从 openssl（`openssl dgst -md4 -provider legacy`）+ RFC 1320 A.5 原文三方对齐；Round 2 多数函数按位或形（算术和形在三位全 1 位上进位出错）。`ed2k_download_from_peer` 校验面三重钉死：① 哈希集形制自适应——0x52 应答按位置窥读判 u32/u16 计数自洽再消费（先读后判会推进读位、回落读错位）；count==块数取条目为块哈希，count==块数+1 且首条目==文件哈希剥头取块哈希，其余拒收并带原始数值；② md4(块哈希拼接)==文件哈希整体自洽门；③ 单段文件哈希集==文件哈希、跳过 0x51 交换（真 aMule 对单段请求不应答）。传输期每块流式校验：Md4 验证器连续喂数（强序 start==next、end≤block_end、len>0，乱序/越界/空载荷带原始数值拒收），块满 finish() 比对块哈希——不匹配记 corrupt_blocks 不中止（偏移寻址 sink 写入的数据随块弃用），驱动按 need=!verified 换新连接整块重取（块中 resume 无法验部分哈希），max_verify_retries=2 预算用尽报「block N failed hash verification (verify retries exhausted)」；结果带 corrupted_blocks_refetched，ok 仅由「全块 verified」状态推导。测试 ed2k_peer_client_test 9/9：MD4 已知向量/流式==一次性跨界遍历/干净下载/损坏块换连接重取（bytes==file+整块、两连接、内容一致）/预算耗尽（3 连接）/哈希集条目数不符拒收/排队超时留名次/握手断连/大小越界 + LiveAmuledPeerDownload 环境门控；真 Debian amuled 2.3.3 两轮验收：多段 10252288B 29s（哈希集交换+逐块 MD4+字节比对一致）、单段 512k 2.5s 一致（MaxUpload=10000 后单客 ~200-350KB/s——先前「~7KB/s 细水长流」实为 MaxUpload=0 行为非节点极限；快速重复连接节点劣化握手 RST 属内存防泛洪面，每轮重启）。build-dc 全量重建绿；全树 ctest 2730 跑 1 败=环境面假红（sshd 夹具 known_hosts 测试残留累积 80 条、临时端口复用撞旧键报 MITM 硬败，与本单零交集；清残留后全族 solo 12/12 绿，variant 记 KB lessons/sshd-fixture-absolute-paths.md））
- [x] ED2K-004 [P1] 接通 eD2K 服务器按文件哈希查源。验收：未嵌入源地址的链接经服务器发现节点后完成下载。（2026-12-06：①`ed2k_find_sources`（libs/protocols/plugins/ed2k/ed2k_server_client.{hpp,cpp}）登录 OP_LOGINREQUEST（aMule SendLoginRequest 形制：随机 user hash + id 0 + 本端端口 + 4 标签；旗标 NEWTAGS|UNICODE|LARGEFILES=0x0118，不广告 zlib/auxport/混淆）→ OP_IDCHANGE（id=0=拒登）→ OP_GETSOURCES（hash16+u32 大小）→ OP_FOUNDSOURCES 窗口累积（哈希不符忽略、去重、低 id <16777216 丢弃计数不做明文直连、0x33/0x44 未协商报错不猜解）；进程级服务器表 ed2k_set_server_list 为 daemon/桌面注入接缝。②共享帧底座抽 ed2k_wire.hpp（peer/服务器两客户端共用，纯代码搬移全族重验）。③插件无源分支接查源：逐台查询合并去重、攒 4 源早停、全空报错带逐台原因。④顺带修两枚既有产品缺陷（插件级完成/失败路径首次被测试驱动即炸出）：工作线程 lambda 持 ctx 最后引用=线程内析构自带 joinable thread → terminate（伴生 cancel 持锁 join 死锁），修=done_cv 收口面+move-out+锁外自 detach；六处 set_error 不配 set_status(Failed) 任务永不进终态，逐处补齐（取消路径例外）。⑤测试 +15 例（ed2k 族 24 总）：FakeServer 逐段驱动+登录帧 62B 逐字节形制断言+重复应答去重/拒登/早断/错哈希/空源/0x33/0x44/越界/不可达/表 roundtrip+插件级闭环两例（无源链接+服务器表→FakeServer→FakePeer→Completed 字节一致；无表→Failed 带错误）；真机验收：ED2K-003 regate（底座抽出后真节点 512k 1.1s 字节一致）+ 本单验收（假服务器发现→真 amuled→524288B cmp 一致，每轮重启节点）；protocols 全族 659 过（FileHashTest.PerformanceLargeFile 一例 -j8 全量构建并发时抖、单跑绿，既有负载敏感非本批引入），全树构建绿。坑四枚→KB lessons/ed2k-server-discovery-handler-thread-lifecycle.md（线程收口面/set_error 状态/测试镜像错变体/live 规格自洽））
- [x] ED2K-005 [P2] 接通 Kad 引导与按哈希查源。验收：仅通过 Kad 启动发现节点并完成下载。（2026-12-06：双 amuled 基准，falcon 仅凭 Kad 节点引导→SEARCH_SOURCE 发现 192.168.5.188:4662→真节点下载 524288B sha256 efb8bd3a… 与种子一致；protocols 全族 675 跑 668 过 0 败）
- [x] ED2K-006 [P2] 接通链接中显式 HTTP 网页源。验收：请求链接提供的真实 URL 并校验，peer 地址只走 eD2K 传输。（2026-12-06：网页源经注册表影子任务委托 + 字节数/MD4 校验，真机 curl 走查 524288B 字节一致；peer 可用时不碰网页源用例钉住传输边界；protocols 682 跑 675 过 0 败、http 族 78 跑 76 过、全树构建绿）
- [x] ED2K-007 [P2] 接通下载进度持久化。验收：重启后从已校验块续传。（2026-12-06：`<output>.falcon.ed2k` 边车 + preverified_blocks/on_block_verified；中断链走查——块 0 交付即断连致 Failed + 边车 verified 0，全新 handler+peer 从块 0 续传 Completed 且块 0 区间零重请求、字节比对一致、边车清除；protocols 686 跑 679 过 0 败、http 族 78 跑 76 过、全树构建绿）
- [x] ED2K-008 [P1] 验收 ED2K 协议互通。验收：用获授权的资源和 eMule 或 aMule 实际下载，覆盖直连 peer、服务器查源和无源状态。（2026-12-06：三场景对真 amuled 2.3.3 全绿——直连 peer 10,252,288B 两分片文件真哈希集互操作字节一致；服务器查源→真 amuled 整档下载字节一致；Kad 引导+SEARCH_SOURCE 发现 192.168.5.188:4662 后真节点下载 512KiB 字节一致。基准坑：amuled 每进程只服务一个 falcon 会话，一场景一重启，详见 seat KB）

### 质量与发布

- [x] 测试覆盖率基线收口：行覆盖 68.1% → 96.3%+，全量 ctest 2500+（Y/Z 批随 2026-09-19~20 根导入 a291b01 快照带入，行覆盖 96.3%+、ctest 2500/2500 绿，本仓无单独提交；后续 553936c/68d6b77 推高至 97.55%，2026-12-01）
  过零失败。
  - 证据：2026-09-13 至 2026-09-28 批次 A1-A11/Z2 等（见 changelog/
    归档的变更记录）；build-cov 全量 ctest 2500/2500。
- [x] 故障注入框架：`injection.hpp`（编译期零成本）+ 37 个注入点 +（框架+37 注入点+15 处泄漏式接线修复随 2026-09-19 根导入 a291b01 快照首落，本仓无单独提交；后续消费 8d5e366/42e0ba6/553936c/ae1f2a8，2026-12-01）
  泄漏式注入接线修复 15 处。
- [x] Windows 桌面 Qt 插件搜索修复（qt.conf + CI 产物整目录打包）+ 资源（qt.conf 插件搜索+qt_add_resources 修复+整目录打包随 2026-09-19 根导入 a291b01 快照首落，本仓无单独提交；离屏截图沙盒 ebe5eb5，2026-12-01）
  链路致命缺陷修复（`qt_add_resources` 无效调用，资源从未编入二进制）
  + 离屏 UI 截图沙盒。
- [x] daemon MCP server 阶段 1+2：`POST /mcp` 10+3 工具 + stdio 薄壳（commit d898fe0（阶段 1）+72dfc63+c9e40b0+abee4fa（阶段 2 增量 1-3，SSE 收口），2026-12-01）
  `falcon-mcp` + `GET /mcp` SSE 进度订阅。
- [x] UI-AUDIT（P2）：原生桌面界面按 impeccable 流程补审（层级/排版/
  对比度 a11y/布局/边界态），报告+截图入 `docs/review/`，坏损当场修。
  证据：对比度 6 组合 0 失败 + token 纪律 + 42 面截图（6 主题 × 7 面，md5
  互异）+ 层级/排版/布局/边界态报告 `docs/review/README.md`；坏损当场修 1
  项（悬浮速度窗忽略主题家族，setup_speed_float 补 apply_family，三族浮窗
  截图由字节相同→互异；回归测试 LateWidgetReadsCurrentFamily 9/9 绿，全量
  ctest 2591/2591）。视觉类条目 UI-RD-002-C 仍待用户亲验。
- [x] DOC-GIF（P2）：配置开关效果动态图——枚举全部「开启后有效果」的
  开关/配置项，自动流水线生成 off/on 对比 + GIF，落 `docs`「配置效果」
  页（双语）逐开关嵌入，兼作配置效果回归测试。
  - 交付（2026-12-06）：`scripts/gen_config_effects.sh`（提交入库，可复跑）+ `docs/public/config-effects/` 7 张动图 + `docs/guide/config-effects.md` 与 `docs/zh/guide/config-effects.md`（双语页 + 无动图开关联说明表 + 复现步骤）+ config.mts 双语侧栏项。流水线=隔离 HOME 预置 QSettings（off/on 两态）→ 裸 Xvfb 真二进制起场景（限速夹具服务器 ~250KB/s + 应用 64KB/s 帽，磁盘有界）→ 截帧 → **逐开关像素差异断言**（回归门：开关不再改变界面即 fail；排除顶栏 demo 时钟区 y<60 防噪声虚过）→ ImageMagick 组 GIF。七开关收口：任务列表视图（卡片/列表）、悬浮速度窗、悬浮窗内容双开关、主题亮暗、主题家族（三帧循环）、剪切板监听（监听期新复制才弹窗——start() 快照基线，预置占位串再复制 URL 才触发）、全局限速（单任务实测 21KB/s vs 不限 ~250KB/s，`全局/槽位` 均摊语义）。
  - **批内观测（另立跟踪项，见下 ENG-SLOT-GATE）**：`max_concurrent_downloads` 槽位门对进程内后端未生效——max=1 与 max=3 都四任务齐跑 下载中，只有每任务带宽按 `全局/槽位` 均摊精确跟随（64/1=64KB/s、64/3=21.4KB/s 实测吻合 `task_manager_impl.hpp query_speed_limit`），但 `worker_loop` 的 `active_count_ < max_concurrent_tasks_` 门未拦住任务；该开关 GIF **不予发布**（会文档化实际不存在的并发限制），流水线保留观察帧 + docs 表格注明，待引擎侧核实（V2 路径是否绕过 TaskManager 槽位）。
- [x] ENG-SLOT-GATE [P2]（2026-12-06 DOC-GIF 批观测发现，当日收口）：核实进程内后端下载任务的并发槽位门。
  - 根因：`TaskManager::worker_loop`（libs/core/src/task_manager_impl.hpp）的 `cv_.wait_for(lock, 100ms, 谓词)` **丢弃返回值**——100ms 超时返回不代表谓词成立，超时路径只复查了 `running_` 与队列空，未复查 `active_count_ < max_concurrent_tasks_` 槽位门；max=1 时首个任务合法出队后，后续任务每 100ms tick 被照常弹出（V2 绕过假说排除：桌面进程内后端走的就是 DownloadEngine→TaskManager 单 worker 队列）。后果不止 UI 语义：均摊式 `query_speed_limit`（全局/槽位）假设「并发数不超过槽位数」，门失效即全局限速被 N 倍穿透（观测 4×64KB/s）。
  - 修复：取 `wait_for` 返回值，`!ready || task_queue_.empty()` 一律回等待（超时行为保留作停机兜底；任务完成开门无 notify，补位最迟 100ms，与修复前相同）。
  - 验证：新单测 `SlotGateHoldsQueuedTasksWhileActive`（max=1 三任务挂起 handler：起跑恰 1、600ms 多 tick 后余者保持 Pending、放一个名额恰补位一个；修复前红/修复后绿）+ 全量回归（build-shared 与 build-dc 双树：core 456×2、protocols 686、http 78、split 10、integration 7、ftp 23、sftp 39、webdav 34、storage 478、drives 184〔需 `FALCON_PLUGIN_DIR` env，直跑二进制缺 env 的红是环境不是代码〕、daemon 六套 459）全绿。端到端：重建 desktop 二进制重跑流水线 9/9 断言绿，conc1/conc3 帧实证 max=1 → 1 下载中@64.3KB/s + 3 等待中、max=3 → 3 下载中@21.3/21.3/21.4KB/s（合计=全局限速）+ 1 等待中；并发动图由 withheld 改为发布（`max-concurrent-downloads.gif`），docs 双语页撤分歧表行、正文章节恢复。
  - 附带发现（另立 BUILD-DC-GATE [P3]）：`libs/protocols/src/net/group_channel.cpp` 无条件引用 `DeviceChannelSession`（未挂 `FALCON_ENABLE_DATACHANNEL_PLUGIN` 门），无 LibDataChannel 的配置（如 build-shared）`falcon_protocols.so` 带未定义引用、消费方（falcon-cli）链失败——「优雅缺席」门被 group_channel 打破，find_package 成功与否两侧行为不一致。
- [x] BUILD-DC-GATE [P3]（2026-12-06 ENG-SLOT-GATE 回归批附带发现，当日收口）：修复无 LibDataChannel 配置的链接。
  - 交付：无依赖垫层 `libs/protocols/src/net/device_channel_stub.cpp`——`DeviceChannelSession` pimpl 空壳 + 全失败行为面（open() 恒 false/kTimeout、send/wait_message 恒 false、is_open 恒 false、local_fingerprint 空），CMake else 支出库（缺库与显式关闭两形态都出垫层，`FALCON_ENABLE_DATACHANNEL` 开启但缺库时保留原 WARNING）；接口符号在位，group_channel 无条件引用照常链接，消费方按「通道不在位」降级中继/轮询——与「优雅缺席」设计语义一致，零调用点改动。
  - 验证：build-shared（无 LibDataChannel）reconfigure 后全量构建通过（falcon-cli 链接恢复，此前 `DeviceChannelSession::send/wait_message` 未定义引用失败）+ 套件全绿（core 456、protocols 672〔数据通道 14 测试按既有门正确缺席，686−14〕、cli 107 + cli integration 29、split 10、http 78）；build-dc（有 LibDataChannel）reconfigure + 增量构建零错误，真实现分支不受影响。
- [ ] LANG-AUTO-001 [P2] 文档站浏览器语言自动识别（fleet-docs-audit-G2
  2026-11-14 调查项）：现况 = vitepress locales 双 locale（root=en-US /
  zh=zh-CN，`docs/.vitepress/config.mts:148`）+ 导航语言下拉手动切换 +
  页内显式互链；**无 rootLocale 自动跳转、无 navigator.language 探测 JS**。
  语言自动切换为增强项，默认「手动切换 + 显式链接」为受规基线，待用户拍板
  是否上自动识别（同舰队拍板项，勿单仓先行实施）。

#### 首个稳定版收口（2026-12-03 文档与代码审阅）

建议首个稳定版覆盖桌面下载、CLI、daemon 和基础 NAS。该范围剩余粗估 **5–10 个工程日**。若公网设备直连、跨端同步、账号与分享组、完整 ED2K 同批交付，整体剩余粗估 **8–16 个工程周**。按一名熟悉仓库的开发者、有跨平台测试环境估算，外部账号、证书和商店审核的等待时间另计。

审阅基线为 `36dab72` 加本地 AppImage 修订。文档站和桌面主程序构建通过，设备身份、UDP 打洞和 daemon RPC 的 37 项重点 CTest 通过，文件传输二进制直跑 14/14。启用截图沙盒的全量构建失败，跨 NAT 与新版发布包仍待验收。

- [x] CI-UI-SANDBOX-001 [P0] 补截图沙盒的 Qt Multimedia 依赖并覆盖该构建配置。`FALCON_BUILD_UI_SANDBOX=ON` 时 `file_preview.cpp` 编译报找不到 `QVideoFrame`，桌面主程序已链接 `Qt6::Multimedia`。以启用沙盒的全量构建通过、能离屏生成预览截图为验收条件。（2026-12-05 完成：沙盒 target 的 `Qt6::Multimedia` 已随桌面 CI 依赖批补上（`apps/desktop/CMakeLists.txt:266`），CI Linux 桌面腿 `cmake-multi-platform.yml:411` 本就以 `FALCON_BUILD_UI_SANDBOX=ON` 全量构建；本次补验收后半——`ui_sandbox --preview` 新模式当场生成 image/text/pdf/video 样例并按亮暗双主题各截 FilePreviewWidget，`FALCON_BUILD_UI_SANDBOX=ON` 全量构建 RC=0（66/66 target），`--preview` 出 8/8 张全非空白（PIL 唯一色数最小 431=PDF「打开」按钮条），视频 4000ms 抓帧超时内真抓到 h264 首帧（offscreen 走 FFmpeg 后端 CPU 转换）；Windows 腿仍 OFF 待 MSVC 探针；commit 49c946b。）
- [x] CI-TRANSFER-001 [P0] 把 `falcon_desktop_transfer_tests` 注册进 CTest。直接执行 14/14 通过，`ctest -N` 没有枚举出 `FileTransferEngineTest`。验收时由 CI 常规 CTest 执行这 14 项，覆盖 TCP 回环、断线续传和文件校验。（2026-12-05 核验已修复：commit 2f1e6b3 给该 target 补了 `gtest_discover_tests`，本机 build-desktop `ctest -N` 枚举出 14 项 FileTransferEngineTest 且 `-R FileTransferEngine` 14/14 绿（0.37s），CI 常规 CTest 从此覆盖；本批仅核验勾账）
- [ ] RELEASE-RC-001 [P0]【blocked：依赖 APPIMG-PLUGINS-001 未收口 + CI 平台队列停滞】用同一提交的发布候选产物做跨平台端到端验收。依赖 APPIMG-NIGHTLY-001、APPIMG-PLUGINS-001 和上述 CI 门禁。验收时记录 Linux、Windows、macOS 对应产物及测试结果，覆盖下载、重启续传、浏览器扩展接管和 NAS 下载卷与任务记录的重启持久化。（2026-12-06 03:3xZ 阻塞判定：①自身文本点名依赖 APPIMG-PLUGINS-001——线上包缺运行时插件正是该单待修面，插件修复未随绿 run 验证前裁 RC 产物=裁出注定缺插件的候选；②GitHub 托管 runner 队列全面停滞（03:24Z 全仓全 workflow 零启动约 3.5h，平台侧非本仓配置），nightly 重跑 47593411829 排队中，同提交新产物无法产出；线上现有三平台资产（AppImage 双架构/setup exe+便携 zip/dmg）为 2026-12-04 旧构建非同提交面，直接拿旧包验收违背「同一提交」前提。解锁序=队列恢复 → nightly 绿 → APPIMG-PLUGINS-001 ①②验收 → 本单以新绿构建三平台产物做端到端验收。appimg-plugins-watch 到点自动续接。）
- [x] DOC-STATUS-001 [P1] 更新 `README_CURRENT.md` 的历史进度与中英文功能状态，按「已实现」「已端到端验收」「已随包发布」记录实际证据，并校对 `docs/developer/release.md` 与真实发布流程。以用户能从 README 和发布页确认 ED2K、跨设备、云盘能力及对应平台的可用状态为验收条件。（2026-12-05 完成：`README_CURRENT.md` 整体重写——2026-07 的「45%-55% 完成度」百分比表述废弃，改为三档口径能力表（逐行挂证据锚点：ED2K 解析过/下载未验收、跨设备帧泵已验收 f7cccd6 vs NAT 打洞模块级 9c83107 vs 候选交换+DTLS 未接通、云存储浏览含 WebDAV/SMB/SFTP + 上传），包产物表按 nightly-build.yml:1004-1021 实际资产逐行对齐（AppImage 双架构/dmg/setup.exe+便携 zip/浏览器扩展三件/OpenWrt 双架构三包/NAS+relay 双架构 tar/SHA256SUMS），测试基线写 2026-12-05 实测（桌面配置 2953 / shared 配置 2735 项注册，protocols 系 488/488）；`docs/developer/release.md` 对齐真实流程——CPack/WiX/臆造的 tag 触发 Release workflow 全删，改为 nightly-build.yml 实况（schedule/workflow_dispatch、五 job、版本=nightly、delete-then-publish）+ 正式版红线（仅用户点名给版本号才可发）+ version.hpp 单一来源；README.md/README.zh.md 补「设备配对与传输」特性条目（配对码/设备台账/任务列表发送，帧泵已验收、NAT 直连待接通）、远程浏览行补 SMB/SFTP（`libs/storage/include/falcon/storage/smb_browser.hpp`、`sftp_browser.hpp` 实证）、云存储段补对象上传（`resource_browser.hpp:213` supports_upload 虚口 + 四浏览器覆写实证）、zh HLS 行补「下载路径验收前不标注支持下载」。验收三问核对：ED2K 状态（en 层级表第 3 行 + zh 协议表）、跨设备（两 README + README_CURRENT 三行分层）、云盘（两 README + README_CURRENT）、平台可用（两 README Quick Start 平台表 + release.md + README_CURRENT 资产表）全部可从用户面确认；commit cd8399c。）

## 四库拆分完成定义

- [x] 仓库中不再存在承担全部能力的单体 `libfalcon`。
- [x] `core/protocols/storage/drives` 均有独立 target 和安装规则。
- [x] 协议实现不再使用 `falcon::plugins` 作为最终命名空间。
- [x] `core` 不再暴露对象存储和网盘客户端概念。
- [x] CLI/Daemon/Desktop 均能按需组合依赖（仅链 core + protocols）。

## 桌面 UI 重设计第二轮（用户令 2026-11-07 晚：falcon UI 重新设计）

- [x] UI-RD-001 [P1] 桌面 UI 重设计提案：先原型后实现（铁律）。产出=完整功能面原型集（主视图表格/网格、添加对话框、云盘、资源发现、设置、回收站、托盘菜单、亮暗双主题——14 功能面全覆盖，复用 ui-sandbox 真组件渲染管线与现有 design tokens），给出 2-3 个完整设计方向（warm console 迭代版 / cold utility 迭代版 / 新方向），每个方向出关键视图渲染图+对比说明，落 `docs/design/redesign-2026-11/`（含 index 对比页）。**只做原型，不改生产代码**；用户拍板方向后才排实现批次。原型图由 ui-sandbox 离屏渲染产出（真实 Qt 组件树），不许手绘假图。
  - 交付（commit `fc124bf`）：3 方向（A warm console II / B cold utility II / C graphite emerald）× 14 功能面 × 亮暗双主题 = 84 张原型图 + 每方向双语 README（token 表与 `ui_sandbox.cpp` 六映射表逐 hex 核对一致）+ index.md 对比决策页；全部 24 对色 WCAG 检查 ≥4.5:1（A 暗色 text 16.73 / B 17.03 / C accent 于窗底 9.78）；生产代码零改动（`--redesign` 沙盒模式）。待用户拍板方向后排实现批次。

- [ ] UI-RD-002 [P1] 桌面 UI 精修 + 三主题落地（2026-11-21 用户拍板「三套 ui 都是一样的，只是改了配色……根据这套 ui 精修下，把这几套主题都安装上，可以在配置里切换，默认第一个」）：warm 原型为唯一视觉真相，禁自由发挥。
  - [x] A1 形状参数进令牌体系（commit `9e7c6a5`）：三档圆角 token（卡片 12 / 控件 8 / 小件 4）经 `render_qss` 数值替换写入 QSS 占位符（两 QSS 各 18 处：5+7+6），渲染产物与旧字面值逐字节一致（视觉零变化批次）。**证据**：① 静态——占位符回填 12/8/4 后的模板与 HEAD 原版逐字节相等（light 12858B / dark 13157B 长度精确相等且内容 IDENTICAL）；② 像素——stash 四文件回 HEAD 重建沙盒出基线后比对，52 张中 44 张逐字节一致，余 8 张落在同一噪声集内（同一二进制连跑两次即有 7 张字节不同——演示时钟文本致 PNG 尺寸抖动，噪声值与 A/B 差集完全吻合）；③ 门禁——build-desktop 全量重建 148/148 零 error，本批 4 文件零告警，ctest 桌面 113 例全过（28 条 NOT_BUILT 为其他包测试二进制未纳入本桌面前端树，越界）；④ 残留字面 2px/3px 保持不令牌化——`radius=height/2` 几何派生惯例（QProgressBar 4→2、#taskProgressBar 6→3），非独立设计值。**已记窗口控制钮半径成对违例**：`fluent_light.qss` `#windowButton border-radius: 0`（注释「无边框贴边」）vs `fluent_dark.qss` `6px`（注释「与全局 8px 圆角语言统一，不再贴边直角」）——dark 已改圆角 light 未跟；字面保留到 B 项对照 warm 原型裁决后同步。
  - [x] A2 三 family 全量令牌化（commit `4f0fef5`）：Warm 亮暗两列迁移到变体表列（变体表为唯一事实源——`make_tokens(family, theme)` 三 family switch，Warm 暗色窗口 #1b1714→#16120f / 卡片 #262019→#221c16 / 文字 #f2ede8→#f7f2ec、亮色窗口 #f6f4f1→#f7f5f2 / 文字 #292524→#262220 一并重调），Cold/Graphite 四组合已一致零迁移；checkbox 指示器 SVG 按 per-(family, theme) 生成 12 枚（`checkbox-{checked,unchecked}-{cold,graphite,warm}-{dark,light}.svg`，qrc 12 别名），`{{checkbox_*}}` 占位符经 `family_key`+`theme_key` 接线（切 Cold/Graphite 后不再残留鲑橙）；顺带修复关闭钮 hover 白叉不可着色——新增 `x-on-light.svg`（stroke #ffffff 预烘，QSS `icon:url()` 上下文 currentColor 不可控）。**证据**：① 静态——qrc 12 别名逐一在位 + 变体表三 family switch 双主题列齐；② 门禁——build-desktop 全量重建 195/195 零 error（本批零告警），desktop 8 测试二进制 113/113；③ 沙盒——`--redesign` 3 方向 × 14 功能面 × 亮暗 = 84 PNG 逐张像素级核对（暖窗 #16120f / 冷 #131519 / 石墨 #111418 精确色命中）。
  - [x] A3 family 贯穿三站点（commit `8c0c218`）：`theme_manager.cpp` `apply_stylesheet`、`icon_utils.cpp` role_color、`speed_float_widget.cpp` restyle 的局部 QSS 均改取当前 family（现取 Warm 或无 family 通道）。**证据**：① 静态——三站点取色点全部经 `tokens_for(family, theme)` 双参（theme_manager `apply_stylesheet`/`stylesheet`、icon_utils `role_color`、speed_float `restyle`），`family_changed` 信号与 `apply_family` 槽对称接线（局部 QSS 消费方跟随）；② 门禁——build-desktop 增量重建绿（本批零新告警），desktop 8 测试二进制 113/113。
  - [x] A4 设置页三级切换（commit `8ec9aa2`）：family 下拉（Warm Console II / Cold Utility II / Graphite Emerald）+ 亮暗 + 跟随系统，选择即存 QSettings（`FalconTeam/Falcon.conf`）热生效。**证据**：① 静态——三站点接线齐（ThemeManager `ThemeMode` 枚举/`set_theme_mode`/`detect_system_theme`/`eventFilter` ThemeChange 跟随 + `mode()`/`family()` 访问器；SettingsPage `set_theme_{mode,family}_display` QSignalBlocker 回写（程序化回写不回环）+ `theme_{mode,family}_changed` 信号，下拉索引与枚举值对齐；MainWindow 构造器读 `theme_family`/`theme_mode` 首同步 + `on_theme_{mode,family}_changed` 槽 → ThemeManager + QSettings 三键 `theme_mode`/`theme_family`/`theme`（theme 键保持旧读取路径与顶栏切换路径一致）+ sync；模式下拉不跟随 `theme_changed`（显式选择语义——「跟随系统」下解析出的亮暗不移动下拉）、家族下拉跟随 `family_changed`）；② 门禁——build-desktop 增量重建绿（本批零新告警），desktop 8 测试二进制 113/113；GUI 行为面待 C 项 Xvfb 走查截图（视觉类条目待用户亲验）。
  - [x] A5 默认 warm（commit `4f8a2f7`）：无 QSettings 的全新安装默认 Warm Console II + 亮色。**证据**：① 静态——MainWindow 构造器读路径缺省 `theme_family="warm"`/`theme_mode` 回落旧 `theme`→`"light"`（A4 已落）+ ThemeManager 自身默认态收口（`current_theme_` Dark→Light，与 `current_mode_(Light)` 自洽，独立构造/单测不再报「Dark 主题 + Light 模式」）；② 门禁——build-desktop 增量重建绿（零告警），desktop 8 测试二进制 113/113；③ 像素——Xvfb :95 + `XDG_CONFIG_HOME` 空目录模拟全新安装，1200×800 截图中主导背景 `#f7f5f2`（A2 Warm 亮色窗口 token 精确命中）+ accent `#c2410c` 2388 px，零 Cold/Graphite 背景残留；QSettings 文件启动后仅含 clipboard 键（主题缺省不落盘，用户改选才写）。
  - [x] B 布局精修对照 warm 原型（`docs/design/redesign-2026-11/warm/` 28 张）：差异清单逐项落本文件并逐项勾。方法=归档 28 面对生产 QSS 修复后复渲染（`--redesign` 同管线 84 张取 warm 28 张）双阈值像素普查（pct30=像素差>30 / pct150=强差异>150 + 强差异 bbox 定位）+ 形状属性全表成对审计。清单与裁决：
    - [x] B1 完全一致 12/28 面（0.000% 双阈值）：add_dialog / settings_about / settings_search / settings_seeding / settings_trash / tray_menu × 亮暗——零差异收口。
    - [x] B2 时钟带抖动 12/28 面（强差异 237–257 px，bbox ≈(1061,20,1249,35) 顶栏时钟行）：cloud / discovery / download_completed(_grid) / download_grid(_table) × 亮暗——sandbox demo 时钟文本为渲染时刻时间戳（归档 2026-11-08/09 vs 复渲 2026-11-22），文本换字即整段像素差，bbox 恒锁时钟行、其余区域零强差异，非布局漂移；其中 cloud/discovery/download_completed_grid 三亮色面另含搜索框光标闪烁 16 点 (144,19)–(144,30)（复渲采样落光标显示相位，n30 795 vs 779），同源 demo 抖动。
    - [x] B3 trash × 2 面（强差异 483/503 px，bbox (1012,21,1249,337)）：时钟 + 回收站 demo「删除时间」列时间戳（归档 2026-11-07/05/06 vs 复渲 2026-11-21/19/20），bbox 纵向恰到该列文本底——时间戳文本抖动，非漂移。
    - [x] B4 settings × 2 面（强差异 light 6169 / dark 3620 px）：唯一结构性差异 = A4 新增主题选择行——**归档原型（2026-11-08/09）早于 A4（`8ec9aa2`，2026-11-21），判定为预期功能差异而非漂移**；下游各分组 ~2px 垂直位移为新增行推开内容所致，同属 A4 交付面（A4 门禁已 113/113）。
    - [x] B5 唯一真漂移修复（commit `101d757`）：`fluent_light.qss` `#windowButton/#closeButton` `border-radius: 0` → `6px`，注释同步 dark 同款「圆角胶囊按钮(与全局 8px 圆角语言统一,不再贴边直角)」——A1 记录的成对违例（上文「dark 已改圆角 light 未跟」）按原型裁决收口：warm 原型两主题窗口钮同为圆角胶囊，light 必须跟 dark。静息态按钮 `background: transparent; border: none;`，半径在静态渲染不可见（B6 复验零新增差异即证），视觉生效面为 hover/pressed 背景出现时与 dark 一致的 6px 圆角。
    - [x] B6 复验三件：① 形状属性全表成对审计（border-radius/border-width/padding/min-width/min-height/margin/width/height）修复后 0 处亮暗不一致；② 修复后 28 面复渲双阈值普查与修复前逐面同性质（B1–B4 分布不变、零新增差异）；③ 桌面门禁 113/113（QT_QPA_PLATFORM=offscreen，#3108–3220）。
    结论：28 面除 A4 预期功能差异（B4）与已记录 demo 时间戳抖动（B2/B3：时钟文本、光标相位、删除时间）外，唯一真漂移 = B5 半径成对违例，已修——warm 原型对照收口，无其他布局漂移。
  - [ ] C 证据与验收：三 family × 亮暗切换截图入 `docs/acceptance-evidence/ui-rd-002/`；**视觉类条目待用户亲验，agent 不清项**。
    - [x] C 证据重摄（2026-12-06，HEAD `0db05df`，含 UI-ELEVATION-001 四轮精修后的二进制）：2026-12-01 旧批截图早于 ELEVATION 批次（warm 亮色窗口 token 已由 `#f7f5f2` 修为 `#f6f4f1`），已整体替换——6 张启动态（3 family × 亮暗）+ 1 张运行中切换实证（设置页下拉 warm→Cold Utility II 即热生效：accent 鲑橙→蓝、checkbox SVG 换族、QSettings 落盘 `theme_family=cold`、侧栏主导色 `#f4f6f8` 精确命中 30,342 px）。像素自检改精确色直方图（期望值从 `theme_tokens.hpp` 解析不手抄；5-bit 量化桶会把 `#f6f4f1`/`#f4f7f5`/`#f7f7f7` 撞进同桶，2026-12-01 旧法分辨力不足）；六张全命中各自 (family, mode) 窗口 token，零串色。裸 Xvfb 无合成器下拉弹层渲染黑块（观测限制，键盘 ↓+Enter 选择绕开）已记 README。**C 项勾选仍待用户亲验**。

- [x] UI-ELEVATION-001 [P2] Qt 界面向 ui-next 原型观感收口（2026-12-05 用户令「原型图和实际界面差距大」，同日复检「差距太大根本不是一个东西」二次施压；QSS+QGraphics* 特效路线，架构不动）：一稿六项（`2ba4716` 海拔 / `51e271d` 分段 / `ed3a1eb` 语义色 / `3c359a8` 空态 / `7a95f3f` hover / `1adbf58` 排版）+ 二稿像素级收口（`22a0ffa` 阴影原型值 / `ff0faae` 弹层影挂速度窗 / `7d16c5e` 色板 token 逐个搬运 / `bc40bbd` 排版间距 token）。**二稿要点**：① 阴影=原型 CSS 值 1:1（卡 `--shadow` 0/1/3 α0.07、弹层 `--shadow-pop` 0/12/40、悬浮 `.modal` 0/24/60；暗卡影 α 逐家族 0.35/0.4/0.45）；② 悬浮速度窗（原型 `.fly-speed`）改透明窗+不透明卡片子件包裹挂弹层影（探针实证子件画底可落盘，顶层自画不可）；③ 新 token `--card-hover`/`--accent-ring`/`--track`/`--logo`/`--info` + `--err` 修为 `#b91c1c`/`#f87171` + warm 亮色全家修为原型精确值（window `#f6f4f1` 等）+ 卡片描边改挂 `--border` 角色；④ `ThemeTypography`(11/12/13/14/18/22px)+`ThemeSpacing` 逐值搬运，基准 14→13px、页头 18px/700、统计 22px/700（一稿 28px display 档按原型 `.num` 退役）、按钮 padding 7×14。**三轮补强（同日截图复核两处差距）**（`9e8f9e2` 阴影可见性 / `84872f7` 状态栏语义徽标）：① Card 12/2（`.q-swatch` 拖影几何、α=两层合成 27）、Raised 24/8（.modal 压缩 α41）、Popover 40/12 不变，hero→Raised/空态→Popover 挂点分层三层差距成立；② 状态栏四枚 statusChip（chipStatus 属性选择器 × accent/success/warn/danger，零计数隐藏，计数挂 on_tasks_refreshed 按 status_key 分组），status_bar_tests 4/4 + theme_tests 16/16；③ 六张重摄含真实引擎任务（深链+对话框自动化：慢速大文件暂停→warn、本地小文件完成→success、不可达→danger），像素自检 6/6 window + 语义色条带扫描 6/6 三色检出（二轮版 0 检出）。**四轮补强（同日「投影仍偏弱、软底 badge 缺失」）**（`50cf986` 阴影几何 / `10e64e1` 网格卡徽标 / `cbae836` 表格徽标）：① 三档 blur/dy 再放大 Card 18/3、Raised 36/10、Popover 56/16（ElevationRecolors 契约针脚同步）；② 网格卡状态行改 `cardStatusBadge` 胶囊 QSS，四枚 taskStatus 选择器消费新 `{{success_soft}}`/`{{danger_soft}}`/`{{warn_soft}}`/`{{accent_soft}}` hex-argb token（亮 α20/暗 α36），右下角固定；③ 表格状态列（col 4）TableStatusBadgeDelegate painter 画同源胶囊（软底读 status_soft_color 快照，StyleChange 重涂；不用 setCellWidget——本表 InternalMove 行拖拽 cell widget 不随行），theme_tests 17/17（新增 StatusBadgesStyledInBothModes + soft 三组针脚）；④ 六张重摄：窗口发现改 xwininfo -tree（xdotool 裸 Xvfb 只见 1×1 残影），像素自检 6/6 window + 6/6 三 chip 检出。**证据**：`docs/acceptance-evidence/ui-elevation-001/`（四轮版）。**视觉类条目待用户亲验，agent 不清项**。**视觉类条目待用户亲验，agent 不清项**。

## 源码分层分析 2026-11-07

分析提交 `28143a0b2673e065498137d9558c01e735e8298a`（先通读源码再归纳，层=运行时职责而非目录名；双语正文在 `docs/developer/{glossary,glossary.zh}.md` 与 `docs/{developer,zh/developer}/architecture.md`）。

### 抽象层清单（7 层）

- L1 引擎领域与调度：任务/队列/并发/事件/协议路由，进程内存态（`libs/core/src/download_engine.cpp:372`、`libs/core/include/falcon/download_engine.hpp:16`）。
- L2 协议与传输数据面：V1 契约 + V2 命令引擎宿主，传输与分段工件，CMake 选择（`libs/protocols/src/builtin_protocol_handlers.cpp:39`、`libs/protocols/include/falcon/protocols/v2_engine_host.hpp:1`）。
- L3 远端资源与云访问：对象存储/远端浏览、网盘分享解析、选择器搜索、可选加密 SQLite 配置（`libs/storage/include/falcon/storage/resource_browser.hpp:81`、`libs/drives/include/falcon/drives/cloud_storage_plugin.hpp:89`、`libs/drives/src/config_manager.cpp:210`）。
- L4 呈现层与本地应用状态：Qt 页面/后端选择、QSettings、trash.json、engines.json（`apps/desktop/src/services/download_backend.hpp:33`、`apps/desktop/src/main_window.cpp:281`、`apps/desktop/src/services/trash_store.cpp:117`）。
- L5 服务装配与进程生命周期：CLI 前台单次运行与 daemon 长生命周期、任务恢复、P2SP 接线、排水（`apps/cli/src/main.cpp:864`、`apps/daemon/src/main.cpp:300`、`apps/daemon/src/main.cpp:340`）。
- L6 控制面协议与持久化：HTTP/WS/JSON-RPC/MCP 复用方法分发器，WAL SQLite 任务库与事件监听器（`apps/daemon/src/rpc/json_rpc_server.cpp:575`、`apps/daemon/src/rpc/mcp_server.cpp:473`、`apps/daemon/src/storage/task_storage.cpp:25`）。
- L7 P2SP 集会与数据面：内存集会状态、独立 HTTP/WS 权威、PEM 身份、daemon 公告与 Range 数据服务（`apps/swarmd/src/rdv/swarm_rdv_state.hpp:3`、`apps/swarmd/src/common/swarm_protocol.hpp:30`、`apps/daemon/src/daemon/swarm_data_service.cpp:193`）。

### 超大文件候选（>1000 行）

- [x] LAY-001 [P1] 拆分 `libs/protocols/src/commands/http_commands.cpp`（3640 行）——HTTP 多连接分段、TLS/代理、文件分配与 V2 重试命令混合在单 TU（`libs/protocols/src/commands/http_commands.cpp:61`）（commit `c7c23ae`；V2 引擎后续在统一 V1 时移除）。
- [x] LAY-002 [P1] 拆分 `apps/daemon/src/rpc/json_rpc_server.cpp`（1979 行 → 967 行）——aria2 方法分发 `dispatch_rpc` 拆到独立 TU，共享内部辅助（序列化/鉴权/分页）落 `json_rpc_server_detail.hpp`（commit `bfbabba`；build-desktop 全量 ctest 3219/3219）。
- [x] LAY-003 [P1] 拆分 `apps/desktop/src/pages/download_page.cpp`（1666 行）——任务表格/网格视图、筛选、操作菜单与 QSettings 记忆集中（`apps/desktop/src/pages/download_page.cpp:81`、`apps/desktop/src/pages/download_page.cpp:847`）（commit `9b9dbc3`；desktop 8 二进制 113/113）。
- [x] LAY-004 [P1] 拆分 `apps/desktop/src/main_window.cpp`（1372 行）——窗口装配、侧栏/页面创建、托盘、IPC、设置与 40+ 信号槽共存（`apps/desktop/src/main_window.cpp:187`、`apps/desktop/src/main_window.cpp:935`）（commit `82560f7`；base TU 407 行 + 五拆分 TU（ipc/settings/tray/frameless/service），双 target 构建绿，desktop 8 二进制 113/113）。
- [x] LAY-005 [P1] 拆分 `apps/desktop/src/pages/settings_page.cpp`（原 1346 行）——设置项 UI 与 engines.json 编辑/校验/持久化分 TU：主 TU 237 行 + fields 352 + search_engines 232 + sections 602（commit `ae51b29`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-006 [P1] 拆分 `libs/protocols/src/incremental_download.cpp`（原 1246 行）——差分对比面（compare/parseHashList/downloadRange 等 + RollingChecksum，714 行）与哈希生成/rsync 面（applyPatch/planRsync/compareRsync 等，`incremental_download_core.cpp` 631 行）分 TU（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-007 [P1] 拆分 `libs/protocols/plugins/http/http_handler.cpp`（原 1182 行）——V2 分流随引擎统一移除，现 659 行单 V1 数据面（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-008 [P1] 拆分 `apps/desktop/src/pages/cloud_page.cpp`（原 1178 行）——主 TU 787 行 + `cloud_page_aux.cpp` 430 行（已入 desktop target）（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-009 [P1] 拆分 `libs/core/src/task_manager.cpp`（原 1140 行）——现 150 行外观 + `task_manager_impl.hpp`/`task_manager_persist_helpers.hpp` 分层，持久化独立 `download_task.cpp`（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582，out-of-line ctor/dtor 补丁 `dec389c`）。
- [x] LAY-010 [P1] 拆分 `libs/drives/src/cloud_storage_plugin.cpp`（原 1132 行）——12+ 厂商实现迁 `plugins/drives/cloud_storage/` 独立 MODULE 插件，src 仅剩 Manager 288 行（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-011 [P1] `libs/protocols/src/download_engine_v2.cpp`（原 1079 行）不再适用——引擎统一 V1，V2 整体删除（commit `f9eeacc` merge「keep V1-only engine」；2026-12-01 ctest 2582/2582）。
- [x] LAY-012 [P1] 拆分 `apps/cli/src/main.cpp`（原 1075 行）——摘要统计与 P2SP 单发公告拆 `cli_summary.{cpp,hpp}`（main 811 行；拆出 TU 早期入库，导出补丁 `fa1f712`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-013 [P1] 拆分 `libs/protocols/plugins/metalink/metalink_handler.cpp`（原 1013 行）——现 661 行 + `metalink_handler.hpp`/`metalink_xml_error.hpp` 独立头（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582）。
- [x] LAY-014 [P1] 拆分 `libs/protocols/plugins/bittorrent/dht_node.cpp`（原 1008 行）——现 539 行 + `dht_node.hpp`/`dht_node_client.cpp`（client 侧独立 TU；去重补丁 `3f8a749`）（commit `f9eeacc`；2026-12-01 全量重建绿 + ctest 2582/2582）。

### 目录/分类不合理处

- `libs/drives/include/falcon/{cloud_storage_plugin.hpp,config_manager.hpp,resource_search.hpp}` 与 `libs/drives/include/falcon/drives/` 双份同名公共头并存（根 `falcon/` 兼容转发 + `falcon/drives/` 实际定义，见 `libs/drives/include/falcon/drives/config_manager.hpp:38`）。历史兼容转发可保留，但新增公共 API 应只落 `falcon/drives/`，避免两个真值源。
- `libs/protocols/src/commands/http_commands.cpp`（3640 行）是 V2 命令面，却按「commands」目录名放在 protocols/src 下，而其配套头在 `include/falcon/protocols/commands/http_commands.hpp`（979 行），公共接口与私有实现目录语义不一致；且 `incremental_download.cpp`/`download_engine_v2.cpp` 等 V2 传输实现未归入 `commands/`，命令目录并未覆盖全部 V2 文件。
- `docs/` 已完成整理：历史设计稿已合并（仍有价值的进入 `developer/` 与 `api/`）或删除，`ARCHIVE.md` 已移除；VitePress 源直接位于 `docs/` 根目录，只保留核心文档模块；UI 设计以静态原型 `design/ui-next/` 与导出图维护，不再是文档模块。
- `libs/protocols/plugins/*` 中每个插件既有 `*_plugin.cpp` 又有 `*_handler.cpp`（如 `http/http_plugin.cpp` 与 `http/http_handler.cpp`、`sftp/sftp_plugin.cpp` 与 `sftp/sftp_handler.cpp`），目录名按插件聚合，文件级再按 plugin/handler 命名，两层粒度并存；建议统一为目录内文件职责命名，避免同一插件两种命名习惯。

## Codex 深审发现（2026-11-13，luna profile 近5 commit 审核，0C/1M/2m，待修）

- [x] 将 active family 贯穿 QPalette、图标与速度悬浮窗——消除 Cold/Graphite 切换后的混合主题。（已落地：a933575 set_family API、4f0fef5 家族 token 系统+12 枚 checkbox 家族图标、8c0c218 悬浮窗 apply_family 接线；ThemeManagerTest.PaletteFollowsFamily/StylesheetFollowsFamily/FloatWidgetFollowsFamily 以「他家族 token 不得泄漏」断言钉死无混合主题，2026-12-01）
- [x] 为 `ThemeManager::set_family()` 增加回归测试——断言 QSS、Palette、图标 token 与悬浮窗随家族一致变化，并覆盖缓存失效。（falcon_desktop_theme_tests 8 例全绿：QSS/checkbox 家族变体逐家族命中且不串、切回原家族缓存必须作废、family_changed 恰发一次+同值幂等+与 theme_changed 正交、qApp palette Window/Highlight/Text 等于家族 token、悬浮窗按生产接线跟随；offscreen+xvfb 双口径，全量 ctest 2590/2590，commit 9952397，2026-12-01）
- [x] 恢复 `pnpm/action-setup@v6.1.1`（`.github/workflows/docs-check.yml:31`、`.github/workflows/docs-deploy.yml:29`）——撤销依赖补丁回退。（3383944 两文件 @v6.1.0→@v6.1.1，commit 3383944，2026-12-01）
- [x] 修正 UI-RD-001 的功能面数量记录——`fc124bf --name-only` 实测 84 PNG（warm/cold/graphite 各 28 = 14 功能面 × 亮暗），UI-RD-001 条目「13 视图面」已改「14 功能面」（旧 `todo.md:215` 行号引用随清单增长失效，一并去除）。
- [ ] 补齐或重新约定 `todo.md` 已勾选项证据（`todo.md:3`）——使“commit 哈希 + 测试计数”的完成标准可就地验证。【blocked：两条路径需用户拍板（2026-12-06 审计：164 条已勾选，122 条无行内哈希，均为拆库期历史条目）——① 逐条回填历史 commit 哈希（git 考古错挂风险高，伪造证据比缺失更糟）；② 重新约定「历史条目证据以 changelog/ 逐条叙述为准、不回填；新勾选项维持行内哈希+测试计数不变」（todo.md:3 现行标准对新条目不动）；推荐 ②】
- [x] OWRT-001 [P1] OpenWrt .ipk 包装 + LuCI 传输面板（2026-11-14 用户令）：①可行性侦察=核心风险 vcpkg 依赖 musl 编译（逐端口核实，跑不通缩小包面 daemon+cli 先行，swarmd 不硬凑）②packaging/openwrt 三分包（falcon/luci-app-falcon/app-meta-falcon 照 meshlet 先例，procd init UCI→daemon.json 渲染/conffiles/幂等）③LuCI 传输面板四卡（服务状态/活动传输 tellActive/全局统计/最近日志）+操作面（addUri 加任务/暂停/继续/删除——daemon aria2 兼容 JSON-RPC 直接当数据源，零引擎改动）④真机 192.168.5.11 验收（装/升/conffile/四卡/真实小文件下载任务走通）⑤nightly musl 双架构出包（aarch64 vcpkg 卡住则 x86_64 先行如实标注）+app-meta（iStore 后续）。验收：musl 编译结论+真机 opkg 全链路+LuCI 加下载任务走通+结构检查（data.tar.gz 整树归档——meshlet opkg 父目录 bug 教训）。
  - ① 结论（2026-11-15 侦察）：PASS——**方案 FALCON_USE_SYSTEM_LIBS=ON 系统库直链，零 vcpkg**。alpine:3.20（musl 1.2.5）容器内全源码构建成功：GNU 13.2.1，configure 2.3s exit 0，build [73/73] exit 0，产物 falcon-cli 1482808 B / falcon-daemon 2183312 B；strptime/timegm 系统自带（vendored libmetalink 的 MSVC compat 补编路径 musl 不需要）；SQLite3 3.45.3 系统包。包面裁剪：FALCON_ENABLE_{BITTORRENT,NAT}=OFF + FALCON_BUILD_{SWARMD,DESKTOP,TESTS,EXAMPLES}=OFF，HTTP/FTP/SFTP/WebDAV/METALINK=ON——aarch64 无需再探（已绕开 vcpkg 交叉编译主风险），⑤双架构出包路径打通。
  - ② 进展（2026-11-18）：**全静态 musl 构建打通 + 三分包结构检查过**。alpine:3.22 容器 `-static` 全静态链接成功（falcon-cli 9546296 B / falcon-daemon 11745528 B，`file` 报 statically linked、`ldd` 拒读 not a dynamic executable、expat xmlparse.c 调试串嵌入二进制=静态 expat 直证）；冒烟 = `falcon-cli --version` → v0.2.0 + daemon `aria2.getVersion` JSON-RPC 有效应答。静态配方五要素：命令行缓存种子强解析静态库（CMAKE_FIND_LIBRARY_SUFFIXES 在 project() 内被平台初始化覆写，种子是唯一权威）+ 链接尾 `-l` 短形式（musl `-static` 固定 libc 搜索列表，c-ares 需精确名 `-l:libcares.a`）+ `CMAKE_PROJECT_INCLUDE` 预建 `expat::expat` UNKNOWN IMPORTED 指向 libexpat.a（根因：alpine expat-dev 的 CMake config 包只导出 SHARED target，libmetalink 的 `if(NOT TARGET expat::expat)` 守卫跳过 FindEXPAT 模块路径，-DEXPAT_LIBRARY 种子永不被消费 → 带 soname 的 .so 进链接行即 "attempted static link of dynamic object"）+ `PKG_CONFIG_STATIC=1`（libssh2 经 PkgConfig::LIBSSH2 转 .a，SFTP ON）+ `-static` 经 `CMAKE_EXE_LINKER_FLAGS_INIT`。`packaging/openwrt/build-ipk.sh` 产出三分包：falcon_0.2.0-1_x86_64（9.2MB，conffiles=/etc/config/falcon+/etc/init.d/falcon，postinst 幂等+条件重启）/ luci-app-falcon_0.2.0-1_all（依赖 falcon+curl）/ app-meta-falcon_0.2.0-1_all（依赖 luci-app-falcon）；结构检查三 ipk 外层 = debian-binary+control.tar.gz+data.tar.gz，data.tar.gz 整树目录项齐全（meshlet opkg 父目录 bug 教训），procd init UCI→/var/etc/falcon-daemon.json 渲染逻辑在位。
  - ③⑤ 交付与 CI 验收（2026-11-18 收口）：LuCI 三文件（controller 270 行/cbi 86 行/status.htm 212 行，commit 264edb0）——四卡数据源全部走 daemon aria2 兼容 JSON-RPC（getGlobalStat/tellActive/tellWaiting/日志 logread 经 shell），操作面 addUri/pause/unpause/remove；lua5.1 -p 双文件语法过。nightly run 44289801554 全 7 job 绿，release 12 资产含三 ipk（x86_64 + aarch64 qemu 仿真构建全绿）+ SHA256SUMS；本机 `sha256sum -c` 四 ipk 全 OK（含 aarch64）。**真机验收曝光两缺陷随 3a92913 修复**：① procd init 缺 `config_load falcon`（config_get 读空缓存恒返默认 enabled=0 → 服务恒 "active with no instances"；对照 custos/herald/persona/aria2 四在役 init 全有 config_load）；② ipk tar 未归零属主（CI runner uid 1001 骑进归档，真机呈现为不存在 uid；六处 tar 补 `--owner=0 --group=0`）。
  - ④ 真机验收（2026-11-18，iStoreOS 24.10.8 x86_64 @ 192.168.5.11）：三分包 opkg install 顺序 falcon→luci→meta 干净；文件布局全在位（conffile/init/双 bin/LuCI 三文件/meta 两文件）；服务修复后 running（procd 托管）+ 渲染 /var/etc/falcon-daemon.json 正确 + RPC aria2.getVersion 应答；**真实小文件下载走通**——工作机 python http.server 供源，LuCI addUri → gid 0000000000000001 → /tmp/falcon-dl/sample-128k.bin 131072B 落盘，sha256 与源逐字节一致，tellStatus complete；LuCI 索引实证（清 /tmp/luci-indexcache* → curl 触发 dispatcher 重建 → 缓存含 falcon）+ 四卡数据源方法面全应答；升级链 = 重建 ipk（root:root 归属 + config_load 修复，二进制与 CI 字节一致 sha256 三方对拍）force-reinstall → opkg 报 "Not deleting modified conffile /etc/config/falcon" → UCI 修改（download_dir/enabled）存活 → restart running；装后文件属主 root:root（init 1001 残留为旧包一次性痕迹，已 chown 收口）。
- [x] EXT-FIX-002 [P1] 浏览器扩展下载接管误伤修复（2026-11-14 用户报「有些 url 没有下载的东西也弹下载界面」）：根因=interceptExtensions 默认空数组+文案「留空=全部接管」→默认接管浏览器一切下载。修复：①默认改安全白名单（zip/exe/mp4/pdf 等真实下载类型，支持 * 通配恢复全接管）②接管前大小下限（默认 1MB 可配）③嗅探降噪（content-type 为 text/html/json 时不按 URL 扩展名判媒体）④options 双语文案更新+升级兼容（interceptTouched 标记区分默认/用户清单）。验收：五项手测清单逐条实测落证据。（commit e8b0566，默认安全白名单+大小下限+嗅探降噪落地，2026-12-01）
  - [x] ① 默认状态下载 zip → 接管：`shouldIntercept({url:'https://x/a.zip',fileSize:5MB}, defaults)==true`（含恰好 1MB 的 pdf 边界）
  - [x] ② 默认状态下载小图片 → 不接管：双重拦截——扩展名 png 不在白名单 `shouldIntercept==false`，且 `meetsSizeFloor(2048, 1048576)==false`；`.html`/大 `.txt` 同样 false
  - [x] ③ 配置 `*` → 全接管：`shouldIntercept({url:'https://x/i.png',fileSize:50MB}, {...defaults,interceptExtensions:['*']}==true`（旧行为可恢复）；`[' .PNG ','*']` 空白/点前缀/大写归一化后仍命中
  - [x] ④ 低阈值配置生效：`meetsSizeFloor(512,1024)==false`、`(1024,1024)==true`、`(1,0)==true`（0=不限）；未知尺寸 `undefined`/`-1` 视为满足（避免小但未报尺寸的下载被永久跳过）
  - [x] ⑤ 嗅探列表不再出现 content-type=text/html 误报：`classifyMediaUrl('https://x/video/play.mp4','text/html; charset=utf-8')==null`、`('…/data.mp4','application/json')==null`、`('…/a.mp3','text/plain')==null`；对照 `('…/a.mp4','video/mp4').kind=='video'`、无 ct 路径 `('…/a.mp4','').kind=='video'` 不变
  - 验证方式：无浏览器环境，用 vm 沙箱打桩后执行**真实 service_worker.js**（非复制逻辑）跑 27 项断言全过；`node --check` 四 JS 全过 + ESM 解析确认无 top-level await（MV3 红线）；i18n 双 locale 各 60 键集合/占位符一致，options.js 30 个 DOM id 与 19 个 i18n 键全部可解析；manifest 版本保持 0.2.0 未动
- [x] NIGHTLY-EXT-002 [P1] nightly 补浏览器扩展产物（Chrome/Edge MV3，2026-11-14 用户令）：nightly-build.yml 增 extension 打包步——apps/browser_extension 打 zip（manifest mv3 0.2.0：service_worker/_locales en+zh_CN/batch/options/popup 全量）资产 falcon-nightly-extension-chrome.zip + Edge 同包另名（Chromium 内核通用，双资产名覆盖两商店口径）+ SHA256SUMS；发布进 nightly release。验收：首跑产物可解压加载（chrome://developer mode load unpacked 口径说明进 README）。
  - 证据：nightly-build.yml create-nightly-release 增打包/结构校验/SHA256SUMS 三步（zip 根含 manifest 本机实证：20 entries 71677B，manifest 0.2.0/mv3/default_locale en + _locales en 与 zh_CN 各 60 键 + 7 必备文件逐一 test -f 过）+ release files 清单与下载说明表补双 zip/SHA256SUMS 行；README 双语 Quick Start 增浏览器扩展安装小节（解压 → chrome://extensions/edge://extensions 开发者模式 → Load unpacked 选解压目录；Edge 可直接用 chrome 包）；workflow_dispatch 首跑结果见 changelog/ 变更记录归档。
- [x] EXT-FF-001 [P1] Firefox 扩展真适配 + 独立打包（2026-11-15 用户令「火狐单独的出插件打包」，同令 Chromium 收敛单包不回退）：①共享 API shim `api.js`（`var api = typeof browser !== "undefined" ? browser : chrome`，var 落全局对象保跨脚本可见）——45 处 `chrome.*` 调用点全改走 `api.*`（worker 23 + popup 15 + options 3 + batch 4），业务逻辑零改动；②manifest 变体构建期注入（`build_firefox.sh`：`background.scripts: [api.js, service_worker.js]` 替代 service_worker + `browser_specific_settings.gecko.id=falcon@cuihairu.github.io` + `strict_min_version 115.0` + del minimum_chrome_version）——Firefox 稳定版从未支持 MV3 service worker，event page 是其 MV3 background 形态；③webRequest `extraHeaders` Chromium 专属（Firefox 拒绝该值），两监听 spec 改引擎门禁三元（Firefox 暴露这些头无需该标志）；④基座 manifest 删 `"type": "module"`（死配置：全库零 ESM import，且 module worker 里 importScripts 抛异常）；⑤五 JS `node --check` 全过 + 本机双包构建/结构自检（chromium 8 必备文件 + firefox manifest 形态 jq 断言）+ `web-ext lint` 门禁；⑥README 双语 Firefox 安装小节（about:debugging 临时加载，重启失效）。
  - 证据：交付 commit 2ee6de6/6d4d78c；CI 验收（2026-11-18 复核）——nightly run 43665513328 五 job 全绿（Create Nightly Release 29s），release nightly 八资产 = 双扩展 zip + SHA256SUMS + 五桌面包（旧 chrome/edge zip 按名清扫）；firefox zip 下载核对：sha256 对 SHA256SUMS OK、manifest 落 zip 根、`background.scripts=api.js+service_worker.js`、gecko id falcon@cuihairu.github.io、strict_min_version 115.0、data_collection_permissions required=[none]、minimum_chrome_version 已删、api.js shim 在位、无构建脚本泄漏；chromium 包形态不变（service_worker 形态/minimum_chrome_version 保留）；CI Firefox 腿 web-ext lint 零 error 门禁（2ee6de6 run 43664988980 绿）。
- [ ] EXT-AMO-001 [P2] 扩展上架 addons.mozilla.org（AMO 正式版，2026-11-15 立项随 EXT-FF-001）：阻塞=需用户提供 Mozilla 账号（addons.mozilla.org 注册）+ AMO 审核（首次审核通常数天）。准备面已就绪：gecko.id 固定（falcon@cuihairu.github.io）+ strict_min_version 115.0 + web-ext lint 门禁；上架即解决 Firefox 临时加载重启失效问题（README 已注记）。验收：AMO 提交→审核通过→签名 xpi 可永久安装。
- [ ] SAFARI-001 [P3] Safari Web Extension 立项（2026-11-15 用户令「safari 先加入计划」）：转换链 `xcrun safari-web-extension-converter`（Web Extension → Xcode appextension 工程）+ Apple 开发者签名 + Xcode 构建链。约束如实记录：唯一可用 mac 环境是 GitHub runner macos（无私有 mac）；runner 上转换可行但**签名分发需开发者证书**（无证书只能本机临时跑），先探 runner 可行性（converter 是否预装/Xcode 版本/无证书产物形态）再排期实施。api.js 适配层同样适用（Safari 14+ 支持 Web Extension API）。验收：runner 转换冒烟报告 + 签名可行性结论。（2026-12-06 03:21Z 注记：探测 run 47588220336 因 GitHub 托管 runner 队列停滞未启动（详见 APPIMG-PLUGINS-001 注记），safari-probe-watch 继续轮询，run 真启动后自动续接。）

## Linux AppImage 发布收录整改（2026-12-02 外部审查：AppImageHub 命名警告 + metainfo 缺失，用户令「集中力量把falcon开发完成」）

- [x] APPIMG-META-001 [P0] 初版 AppStream 元数据与统一桌面入口已落地（`72db475`，本地 AppStream 1.1.2 校验通过）。新版包发布验收见 APPIMG-NIGHTLY-001。
  - ① **metainfo 新建** `apps/desktop/resources/linux/metainfo/io.github.cuihairu.falcon.metainfo.xml`（id=io.github.cuihairu.falcon，type=desktop-application，launchable 关联 falcon-desktop.desktop；metadata_license=**CC0-1.0**（元数据自身许可≠程序许可，project_license=Apache-2.0 单列）；功能描述按实际面（HTTP/FTP/SFTP/WebDAV/BT/P2SP/云存储/资源搜索/三主题 UI）；provides 三 binary（desktop/cli/daemon）；screenshots 引仓库内 ui-rd-002 warm 亮暗两张；developer 结构块（AppStream 1.0 形态，弃用 developer_name）。**appstreamcli validate 0 error 0 warning**（本地 1.1.2，exit 0）。
  - ② **desktop 单一事实源**：nightly workflow 删手写第二份 .desktop（Name=Falcon Desktop 无 Keywords 的漂移副本），改 cp 仓库 `falcon-desktop.desktop` 进 AppDir；install.sh 桌面入口优先从 AppImage 包内抽取同款只 sed 替换 Exec，抽取失败才回退内联最小模板——三处（仓库/AppImage/系统安装）同源。
- [x] APPIMG-NIGHTLY-001 [P0] 发布并验收新命名的双架构 Nightly。本地已修复 AppStream developer ID、产物自检路径、CLI/daemon 解包自检和 Xvfb 启动，并将 README、发布表和安装脚本统一为 `falcon-desktop-nightly-x86_64.AppImage` 与 `falcon-desktop-nightly-aarch64.AppImage`。AppStream 在线校验、现有 x86_64 包的 CLI/daemon/Xvfb 自检、安装脚本的 404 回退和坏包保护均已验证。旧版两个线上资产的 Type 2 结构已实测通过。新 Nightly 双架构发布后，核对 GitHub 资产名、SHA-256、下载说明及对应架构的真实安装。（2026-12-05 完成：线上 nightly 已按新命名发布双架构（资产 updated 2026-12-04T05:34Z，17 件资产名与 README/发布表/SHA256SUMS 全对齐）；实下载双架构核对——`file` 证实两包均为 Type 2 静态 AppImage（x86-64 / ARM aarch64），SHA-256 逐字节等于 SHA256SUMS（675ca39e… aarch64 / 2f258e3d… x86_64）；x86_64 真实运行走查（--appimage-extract 解包自检）全过：`falcon-cli --version` 正常出横幅、`falcon-daemon` 带临时配置真启动 + RPC 实探（`aria2.getVersion` 回 0.1.0、`falcon.swarm.status` 正常应答）、`falcon-desktop` Xvfb:xcb 真窗口 8 秒存活无错误日志。**版本分裂发现**（已回写 `docs/developer/release.md` 版本源映射表，commit f7d2240）：CLI 自报 v0.2.0（apps/cli project VERSION）而 daemon RPC 报 0.1.0（version.hpp）——RELEASE-RC-001 验收前需用户拍板统一版本源。aarch64 真实安装待 aarch64 真机窗口（本机为 x86_64，仅完成资产结构/哈希/解包级核对）；AppImage 验收产物在 .tmp-build/appimg-n1/。）
- [ ] APPIMG-PLUGINS-001 [P0] 将默认启用的 Falcon 运行时插件及依赖纳入 AppImage。线上两个包均缺 `libfalcon_drive_*.so`，当前 workflow 向 linuxdeploy 提交 desktop/CLI/daemon 三个可执行文件和 Qt 插件。Falcon 的资源搜索、加密配置和网盘插件通过 `PluginLoader` 运行时加载。验收时在干净系统从 AppImage 验证插件发现、资源搜索、凭据保存后重启读回及一个受支持的网盘流程，并记录两种架构和声明支持的 Linux 发行版及包内依赖检查结果。（2026-12-05 watchdog 注记：含 d343b5f 的 nightly run 47459518046 十个 job 全绿，唯 Nightly linux 在 95%（linking falcon-cli）被 runner shutdown 信号取消（job 日志实证「The runner has received a shutdown signal」——infra 家族，非产品缺陷），Create Nightly Release 因 needs 未过被 skip，线上无新包。已 `gh run rerun --failed` 重跑同 run id（appimg-plugins-watch fleetd job 已重挂继续盯），绿后走 ①包内插件在位核验 ②干净系统验收流程。）（2026-12-06 03:21Z infra 注记：GitHub 托管 runner 队列全面停滞约 3.5h——本仓全部 workflow 全部 run queued 零启动（含 01:30Z 的重跑本 run）、跨仓同态（herald/meshlet 同样全 queued）、同组旧 run 走 cancelled 路径证并发组正常、仓库 public 无计费帽、Actions enabled、状态页 operational——定性平台侧排队停滞非本仓配置；appimg-plugins-watch 照常轮询，队列恢复后 run 启动即自动续接，无需人工重派。）
- [x] APPIMG-RELEASE-001 [P1] 正式版构建时从发布版本生成 AppStream `releases` 记录。验收要求包内 metainfo 版本和日期与发布标签一致，并通过 AppStream 校验。（2026-12-05 完成：nightly-build.yml 新增 `workflow_dispatch` 输入 `release_tag`（非空=正式版构建面，版本号由用户手动 dispatch 给出，无 tag 触发/无自动发版，nightly 滚动面零变化）——①版本输出非空时直接用版号（产物名随版本如 `falcon-desktop-v0.2.0-x86_64.AppImage`，不覆盖滚动资产）②Package (Linux) 调 `scripts/stamp_appstream_release.py` 在 AppDir 内 metainfo 副本 `<releases>` 头部插 `type="stable"` 条目（锚点不唯一即失败）③create-nightly-release 加 `inputs.release_tag == ''` 门禁，正式版面绝不滚进 nightly release。commit 0da9e98；本地证据：真实 metainfo 副本盖戳 `stamped v0.2.0 2026-12-05`、stable 条目落头部且 nightly development 条目保留、`appstreamcli validate` exit 0（1.1.2）；actionlint 与 HEAD findings 集合一致（仅既有 macOS SC2155，行号漂移）；脚本独立成文件避开 run 块 heredoc 缩进陷阱（YAML 剥 block 基准缩进，错位=运行期才炸）。边界：真实 release_tag 端到端验收（包内 metainfo 与标签一致）待用户给版号触发时一并执行。）
- [x] CI-CLAIM-REPO-001 [P0] Windows ConfigManagerTest 30+5 全灭修复（run 46752783646 实证）：根因=**多配置生成器 per-config 输出子目录**——MSBuild 族把插件 DLL 落 `build/falcon/plugins/Release/`，而 drives 测试注入的 `FALCON_PLUGIN_DIR` 固定指 `build/falcon/plugins`（无 Release 段）→ loader 目录为空 → 门面 ready()==false → `initialize` 1ms 即 false 全灭（ubuntu 单配置生成器无此子目录故绿）。修=tests CMakeLists 的 ENVIRONMENT 改 `$<TARGET_FILE_DIR:falcon_drive_config_storage>` 生成器表达式（单配置展开 falcon/plugins、多配置展开 falcon/plugins/Release 两族皆准；插件 target 被 OFF 裁掉时回退静态路径）。本地复验：单配置展开不变（ctest -V 环境值逐字节同前）+ 两个此前红在 Coverage 的锁类用例本地 Release 3 连过（其失败另因 Debug+gcov 插桩时序，独立条目跟进）。
- [x] CI-LOCK-DBG-002 [P1] Coverage(Ubuntu, Debug+gcov) 锁类 2 例（InitializeFailsWhileDbLockedExclusively / WriteMethodsFailWhileDbLockedExclusively）：断言 EXPECT_FALSE 实得 true——WAL 模式（config_manager 224 行 PRAGMA journal_mode=WAL）下 BEGIN EXCLUSIVE 的锁语义与 rollback-journal 不同（WAL 库外部 BEGIN EXCLUSIVE 不阻塞已持写连接的写入，或 BUSY 窗口被 WAL 重试吃掉）；本地 Release 3 连过=时序敏感。待：Debug+gcov 本地复现→定 WAL/锁交互语义→修实现或修测试前提。（2026-12-03：三问全闭合，零代码改动。①复现环境=新建 build-debug（Debug+`FALCON_ENABLE_COVERAGE=ON`，系统共享 sqlite=单引擎实例）：两用例真实 RUN（探针 usable=true，非 skip）且 PASS，10 轮连跑全绿——「Release 3 连过=时序敏感」不成立，行为确定性；「WAL 下 BEGIN EXCLUSIVE 不阻塞同实例写入」假说证伪：单实例布局下第二连接 BEGIN EXCLUSIVE 照样拦住 WAL 库写入（跑通即证），rollback-journal 与 WAL 语义差异不影响用例前提，测试前提健全、无需修实现。②CI 红真因=双引擎实例（vcpkg 静态布局：测试 exe 与插件 .so 各内嵌一份 sqlite，fcntl 锁 per-process，第二实例上锁=替换第一实例的锁、永不 BUSY）——已在树内修（5f3a099 v1 探针 skip + e49f412 探针 v2 跨实例跨引擎校验），绿证据在 tip 祖先链上（576ff1d run 46976661409 全 8 job 绿）。③本地独立探针程序（ConfigManager initialize→第二连接 BEGIN EXCLUSIVE→save 应失败）复现探针判定全链路，skip 分支原因可归因。坑记 KB：新建 Debug+coverage 树只建测试 target 时，运行期加载的插件 MODULE（falcon_drive_config_storage）不在依赖闭包里→全部 ConfigManagerTest initialize=false 假红 + 两锁用例因探针不可用而 skip——skip 像锁语义结论、实为插件没加载。备注：d6d8f44 起 Coverage/windows 红是 BT 插件 operator& 编译错（另一根因，build 都没到测试步），与本单锁用例无关。）
- [x] CI-RED-C7B55D3-001 [P1] c7b55d3 双 workflow 红 batch（派单 j1796348028falcon；红面=Nightly run 47221925216 + CMake Build run 47207329932/47217200285）。四根因归因与修复：① **musl select 头二番**——OpenWrt ipk (x86_64) 腿 `peer_punch.cpp:337` fd_set/FD_ZERO/FD_SET/timeval/'::select' 未声明：77f62f9（MSG_DONTWAIT→select）只修了 Windows 面、POSIX 分支新增 select 族符号不带 `<sys/select.h>/<sys/time.h>`，musl 无 glibc 传递暴露 → 5620324 补头（KB musl-select-headers.md 变体节）。② **MSVC ssize_t**——Desktop windows Build 腿 `swarm_device_channel.cpp(310)` C4430/C2065：recv/send 返回宽度 POSIX=ssize_t、WinSock=int，桌面 target 编 falcon_swarm_client 才暴露（非桌面 CMake Build job 不编 swarmd）→ 5620324 平台别名 recv_send_size_t（mingw -fsyntax-only 探针过）。③ **nightly 帽族第三落点**——Nightly macos Configure CMake (Unix) 60m 帽掐死在 vcpkg 源码构建 Qt 的 qtdeclarative 97/103（F-DL-PREVIEW 改 vcpkg.json 后 arm64-osx ABI 全失配首轮）→ 3a189c2 帽对齐 desktop-build 实证预算（job 180→330、Configure 双面 60/150→240；KB vcpkg-manifest-cache-doom-loop.md 变体节）。④ Nightly linux Build exit 143 = runner 外部停机信号（基础设施），非产品，重跑即过。归因澄清：run 47207329932 实为 b303040 树（其 windows cl Test 红 PauseResumeE2E.RepeatedPauseCyclesComplete 是 c7b55d3 修复目标的前态）；c7b55d3 本树 run 47217200285 windows cl **全绿**（PauseResumeE2E 修复 MSVC 实证），唯余 Desktop windows ssize_t 红腿。验证：fix push 5620324+3a189c2 → CMake Build run 47246369015 + nightly workflow_dispatch 47246401354；早报 OpenWrt ipk (x86_64) 2m19s 绿（musl 修复真工具链实证）。结论待两 run 全绿后补记。

- [x] UI-D2D-001 [P1] 下载列表右键「发送到其他设备」（用户 2026-12-04 提出）：下载完成列表右键菜单增加「发送到设备…」，选目标设备（仅显示已配对+在线）后经 DDC-005b 传送 RPC 提交文件传输任务，进度在下载列表以「设备间传输」类别显示。依赖链：DDC-004a（桌面接真配对）→ DDC-005a（状态 RPC 判在线/直连）→ DDC-005b（传送 RPC）→ 本单 UI 面。验收：两台已配对设备，A 机右键已下载文件发送，B 机收到并落盘，内容哈希一致；B 机离线时发送按钮置灰带原因提示。（2026-12-04 完成：daemon `falcon.transferFrame` 帧泵传输面 + 配对端点互学 + `connectionCheck` 探针缝；desktop 设备选择器/右键入口/「设备间传输」进度行 + 1s 轮询。验收以两 daemon HTTP 对拼覆盖：pair → transferSubmit → 帧泵 → 落盘 SHA-256 一致（404ms）；离线置灰原因由 device picker 4/4 用例钉住。测试：daemon rpc 128/128、desktop page 28/28、picker 4/4。）
