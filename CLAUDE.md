# Falcon 下载器 - 项目架构文档

## 变更记录 (Changelog)

> **变更条目不再写在本文件里。** CLAUDE.md 每个会话全文常驻上下文，Claude Code 的单文件警戒线是 40,000 字符：根目录文件超限 = 每个会话白耗上下文，子目录文件超限 = 只加载前 40k、排在变更记录后面的正文被截掉。本段只留指针。
>
> - **历史条目**（2025-12 ～ 2026-11，共 144 条）已整体迁至 `changelog/`，按月分文件：`changelog/<YYYY-MM>.md`；索引与约定见 `changelog/README.md`。
> - **新条目**写在当月归档文件**顶部**：`changelog/<YYYY-MM>.md`（当月文件不存在则新建，文件头两行照抄既有月文件）。格式不变：`### YYYY-MM-DD - 标题` + 要点 bullet。
> - **查历史**：`grep -rn "<关键词>" changelog/`，或按大致日期直接读对应月份文件。
> - **子包**：`apps/daemon`、`apps/desktop` 已迁出至 `changelog/apps/<包名>/<YYYY-MM>.md`；其余子包的变更记录暂留各自 `CLAUDE.md`，逼近警戒线时用 `python3 scripts/archive_claude_changelog.py <CLAUDE.md>` 迁出，`--check` 自检全部体积。
> - 跨批次通用教训见「AI 使用指引 › 踩坑速查」，细节按日期回查归档。

---

## 项目愿景

**Falcon（猎鹰）** 的目标定位是「统一资源传输引擎」（Universal Resource Transfer Engine）：一个现代化、跨平台的 C++ 解决方案，采用 Monorepo 架构，围绕统一引擎承载多协议传输（HTTP/FTP/SFTP/WebDAV）、P2P 与多源（BitTorrent/Metalink/P2SP）、对象存储访问（S3/OSS/COS/Kodo/Upyun）与资源浏览/发现，并以 CLI、Daemon、桌面端多形态交付（aria2 兼容参数与 RPC 是兼容层，不是定位本身）。

### 核心目标
- 打造一个轻量级、高性能的下载引擎核心库（libfalcon-core）
- 标准下载协议作为独立库（libfalcon-protocols）
- 对象存储与资源浏览作为独立库（libfalcon-storage）
- 网盘与云存储作为独立库（libfalcon-drives）
- 提供直观易用的 CLI 工具（falcon-cli）
- 支持后台守护进程模式（falcon-daemon）
- 预留 GUI 桌面应用与 Web 管理界面扩展能力
- 保持跨平台兼容性（Windows/Linux/macOS）
- 异步架构，支持大规模并发下载

### 发展阶段
- **第一阶段（MVP）**：HTTP/HTTPS 基础下载、CLI 工具
- **第二阶段**：FTP、BitTorrent/Magnet、断点续传
- **第三阶段**：ED2K（电驴）、私有链接解析（thunder://）、HLS/DASH
- **第四阶段**：Daemon 后台服务、RPC 接口、GUI/Web 应用

---

## 架构总览

### 设计原则
- **SOLID 原则**：保证代码可维护性和可扩展性
- **插件化架构**：协议处理器作为独立插件，方便新增/移除协议
- **异步优先**：基于现代 C++ 异步模型（std::async、协程或第三方异步库）
- **接口隔离**：核心库与应用层完全解耦，可独立作为库被其他项目引用
- **Monorepo 管理**：所有模块统一版本控制，便于依赖管理与协同开发

### 架构分层

```
┌─────────────────────────────────────────────────────────┐
│           应用层 (apps/)                                 │
│  ┌──────────────┐  ┌──────────────┐  ┌──────────────┐  │
│  │   desktop    │  │     web      │  │   (future)   │  │
│  │  GUI 桌面应用 │  │  Web 管理界面 │  │   移动端等    │  │
│  └──────────────┘  └──────────────┘  └──────────────┘  │
└──────────────────────────┬──────────────────────────────┘
                           │
┌──────────────────────────▼──────────────────────────────┐
│          工具层 (libs/)                              │
│  ┌──────────────┐  ┌──────────────┐                     │
│  │ falcon-cli   │  │falcon-daemon │                     │
│  │  命令行工具   │  │  后台守护进程 │                     │
│  └──────┬───────┘  └──────┬───────┘                     │
│         │                 │                             │
│         └─────────┬───────┘                             │
│                   │                                     │
│  ┌────────────────▼────────────────┐                   │
│  │       核心库 (libfalcon-core)    │                   │
│  │   下载引擎 / 任务管理 / 事件系统  │                   │
│  │   插件注册接口 / 通用基础设施     │                   │
│  └───┬──────────┬──────────┬───────┘                   │
│      │          │          │                            │
│  ┌───▼───┐ ┌───▼───┐ ┌───▼───┐                        │
│  │proto- │ │storage│ │drives │                         │
│  │cols   │ │       │ │       │                         │
│  │HTTP   │ │S3/OSS │ │网盘   │                         │
│  │FTP/BT │ │COS等  │ │云存储 │                         │
│  │ED2K等 │ │资源浏览│ │搜索等 │                         │
│  └───────┘ └───────┘ └───────┘                         │
└────────────────────────────────────────────────────────┘
                     │
┌────────────────────▼────────────────────────────────────┐
│       基础设施层 (third_party/ & 系统库)                 │
│  libcurl, libtorrent, OpenSSL, spdlog, SQLite, json...  │
└─────────────────────────────────────────────────────────┘
```

### 依赖方向

```
falcon_protocols  →  falcon_core
falcon_storage    →  falcon_core
falcon_drives     →  falcon_core
```

禁止反向依赖：`core` 不依赖 `protocols/storage/drives`。

---

## 模块结构图

```mermaid
graph TD
    A["(根) falcon"] --> B["libs/"];
    B --> C["libfalcon-core"];
    B --> D["libfalcon-protocols"];
    B --> E["libfalcon-storage"];
    B --> F["libfalcon-drives"];
    B --> G["falcon-cli"];
    B --> H["falcon-daemon"];
    B --> P["falcon-swarmd"];

    A --> I["apps/"];
    I --> J["desktop"];
    I --> K["web"];

    A --> L["cmake/"];
    A --> M["third_party/"];
    A --> N["docs/"];
    A --> O["examples/"];

    D -->|depends on| C
    E -->|depends on| C
    F -->|depends on| C

    click C "./libs/core/CLAUDE.md" "查看核心库文档"
    click D "./libs/protocols/CLAUDE.md" "查看协议库文档"
    click E "./libs/storage/CLAUDE.md" "查看存储库文档"
    click F "./libs/drives/CLAUDE.md" "查看网盘库文档"
    click G "./apps/cli/CLAUDE.md" "查看 CLI 文档"
    click H "./apps/daemon/CLAUDE.md" "查看 Daemon 文档"
    click P "./apps/swarmd/CLAUDE.md" "查看 swarmd 文档"
```

---

## 模块索引

| 模块路径 | 职责 | CMake Target | 状态 |
|---------|------|-------------|------|
| `libs/core` | 下载引擎/任务管理/事件系统 | `Falcon::core` | 开发中 |
| `libs/protocols` | HTTP/FTP/BT/ED2K/HLS 等协议 | `Falcon::protocols` | 开发中 |
| `libs/storage` | S3/OSS/COS/Kodo/Upyun 对象存储 | `Falcon::storage` | 开发中 |
| `libs/drives` | 网盘/云存储/搜索/配置管理（C11 ABI 宿主） | `Falcon::drives` | 开发中 |
| `libs/common` | 共享 RPC 客户端/WS 帧协议/DaemonCore（回收站见 `libs/task_files`） | `Falcon::rpc_client` / `Falcon::daemon_core` | 开发中 |
| `apps/cli` | 命令行下载工具 | `falcon-cli` | 开发中 |
| `apps/daemon` | 后台守护进程 + RPC 服务 | `falcon-daemon` | 开发中 |
| `apps/swarmd` | P2SP Rendezvous Service（发现/会合服务）+ 节点侧 SwarmClient | `falcon-swarmd` | 开发中（阶段 0） |
| `apps/desktop` | GUI 桌面应用（Qt6） | `falcon-desktop` | 开发中 |
| `apps/web` | Web 管理界面（预留） | — | 规划中 |

---

## 运行与开发

### 构建系统
- **CMake 3.15+**：主构建工具
- 支持三平台：Windows (MSVC/MinGW)、Linux (GCC/Clang)、macOS (Clang)
- Monorepo 模式：顶层 CMakeLists.txt 通过 `add_subdirectory()` 组织子项目

### 依赖管理
- 推荐使用 **vcpkg** 或 **Conan** 管理第三方依赖
- 或通过 Git Submodules 引入（放在 `third_party/`）

### 主要依赖项
| 依赖 | 用途 | 版本要求 |
|------|------|---------|
| libcurl | HTTP/FTP 协议支持 | 7.68+ |
| OpenSSL | HTTPS/TLS 支持 | 1.1+ |
| libtorrent-rasterbar | BitTorrent 协议（可选） | 2.0+ |
| spdlog | 日志库 | 1.9+ |
| nlohmann/json | JSON 配置解析 | 3.10+ |
| SQLite3 | 任务持久化 + 加密配置管理 | 3.35+ |
| Qt6 | 桌面应用（可选，base/svg） | 6.2+ |
| GoogleTest | 单元测试 | 1.12+ |

> 注：daemon 的 RPC 是自实现的 Falcon 原生 JSON-RPC（HTTP + WebSocket），**无 gRPC 依赖**；CLI 参数解析为手写 `arg_parser`，**无 CLI11 依赖**。

### 编译步骤

```bash
# 1. 克隆仓库
git clone https://github.com/yourusername/falcon.git
cd falcon

# 2. 安装依赖（以 vcpkg 为例）
vcpkg install curl openssl libtorrent spdlog nlohmann-json sqlite3 gtest

# 3. 配置 CMake
cmake -B build -S . -DCMAKE_BUILD_TYPE=Release \
      -DCMAKE_TOOLCHAIN_FILE=[vcpkg-root]/scripts/buildsystems/vcpkg.cmake

# 4. 编译所有模块
cmake --build build --config Release

# 5. 运行 CLI 工具
./build/bin/falcon-cli --help

# 6. 启动 Daemon（可选）
./build/bin/falcon-daemon --config daemon.json
```

### 开发模式编译

```bash
# Debug 模式 + 测试 + 示例
cmake -B build -S . \
  -DCMAKE_BUILD_TYPE=Debug \
  -DFALCON_BUILD_TESTS=ON \
  -DFALCON_BUILD_EXAMPLES=ON \
  -DFALCON_BUILD_DAEMON=OFF  # 可选关闭 daemon

cmake --build build
ctest --test-dir build --output-on-failure
```

### 独立模块编译

```bash
# 仅编译核心库
cmake -B build -S . -DFALCON_BUILD_CLI=OFF -DFALCON_BUILD_DAEMON=OFF -DFALCON_BUILD_DESKTOP=OFF -DFALCON_BUILD_EXAMPLES=OFF
cmake --build build --target falcon_core

# 仅编译协议库（自动包含 core）
cmake --build build --target falcon_protocols

# 仅编译 CLI
cmake -B build -S . -DFALCON_BUILD_DAEMON=OFF -DFALCON_BUILD_DESKTOP=OFF
cmake --build build --target falcon-cli
```

---

## 测试策略

### 测试框架
- **Google Test (GTest)**：单元测试与集成测试
- **CMake CTest**：测试运行器
- **Google Benchmark**：性能测试（可选）

### 测试覆盖率目标
- 核心库与 SDK（`libs/common`、`libs/connects`、`libs/core`、`libs/download`、`libs/scheduler`）：**≥ 98%**
- 其他第一方代码（可选协议/存储/媒体/网盘插件、`libs/task_files` 与非 Qt 应用 daemon/cli/swarmd/market_updater/crash_handler）：**≥ 80%**
- CI 口径（`Coverage (Ubuntu)` + 根 `codecov.yml`）：量上述核心库与插件/非 Qt 应用（desktop 需要 Qt，不在此 job 编译；tests/third_party/examples/docs 排除）；gcovr 分别以 `--fail-under-line 98` / `--fail-under-line 80` 硬门禁，按 `core-sdk` 与 `other` 两个 flag 上传 Codecov，项目/组件/patch 状态同样锁定 98% / 80%，每模块一个 Codecov component 便于看各库单列数字；`scripts/verify_codecov_targets.py` 守卫配置不被放宽

### 测试分类
1. **单元测试** (`libs/*/tests/unit/`)
   - 每个类/模块独立测试
   - 使用 mock 隔离外部依赖（如网络、文件系统）

2. **集成测试** (`libs/*/tests/integration/`)
   - 端到端流程测试（下载小文件、断点续传、多任务等）
   - 需本地测试服务器或公开测试资源

3. **性能测试** (`libs/libfalcon/tests/benchmark/`)
   - 使用 Google Benchmark
   - 测试下载速度、并发性能、内存占用

### 持续集成
- **GitHub Actions**：多平台构建 + 测试（Ubuntu/Windows/macOS）
- **代码覆盖率**：Codecov 或 Coveralls
- **静态分析**：clang-tidy、cppcheck

---

## 编码规范

### C++ 标准与风格
- **标准**：C++17（全库统一，CMakeLists 与各 target `cxx_std_17` 已锁定；升级前需先核对三平台编译器与系统 Qt 支持矩阵）
- **命名规范**：Google C++ Style Guide 或 LLVM Coding Standards
  - 类名：PascalCase（`DownloadEngine`）
  - 函数/变量：snake_case（`start_download()`）
  - 成员变量：`m_` 前缀（`m_task_queue`）或下划线后缀（`task_queue_`）
  - 常量：全大写 + 下划线（`MAX_RETRY_COUNT`）

### 代码组织
- **头文件**：
  - Core 公共 API 放在 `libs/core/include/falcon/`
  - Protocols 公共 API 放在 `libs/protocols/include/falcon/`
  - Storage 公共 API 放在 `libs/storage/include/falcon/`
  - Drives 公共 API 放在 `libs/drives/include/falcon/`
  - 使用 `#pragma once` 或传统的 include guard

- **源文件**：
  - 一个类一个文件（除非是紧密相关的小类）
  - `.cpp` 文件按模块组织在对应目录

### 注释与文档
- 使用 **Doxygen** 风格注释
- 所有公共 API 必须有详细注释（参数、返回值、异常、示例）
- 复杂逻辑添加行内注释说明意图

示例：
```cpp
/**
 * @brief 启动下载任务
 *
 * @param url 下载链接（支持 http/https/ftp/magnet 等）
 * @param output_path 保存路径（绝对路径或相对路径）
 * @param options 下载选项（可选，包含并发数、超时等）
 * @return DownloadTask* 任务对象指针，失败返回 nullptr
 * @throws InvalidURLException 当 URL 格式非法时
 */
DownloadTask* start_download(const std::string& url,
                              const std::string& output_path,
                              const DownloadOptions& options = {});
```

### 异常处理
- 使用异常处理错误（非性能关键路径）
- 自定义异常类继承自 `std::exception`
- 关键异常定义在 `libs/core/include/falcon/exceptions.hpp`

### 资源管理
- 使用 **RAII** 原则
- 智能指针优先：`std::unique_ptr`（独占所有权）、`std::shared_ptr`（共享所有权）
- 避免裸指针传递所有权

### 线程安全
- 所有公共 API 必须是线程安全的或明确标注非线程安全
- 使用 `std::mutex`、`std::lock_guard`、`std::shared_mutex` 等
- 避免死锁：固定加锁顺序、使用 `std::scoped_lock` 多锁

### 格式化工具
- 使用 **clang-format** 自动格式化
- 配置文件：`.clang-format`（基于 Google 或 LLVM 风格）
- Git pre-commit hook 自动运行

---

## AI 使用指引

### 推荐交互方式
1. **架构设计**：先讨论模块划分、接口设计，确认后再生成代码
2. **接口优先**：先定义头文件与接口，再实现具体逻辑
3. **增量开发**：逐模块开发，每次明确当前模块的依赖关系
4. **测试驱动**：为每个新功能同时提供单元测试代码
5. **文档同步**：每次架构变更时更新对应模块的 `CLAUDE.md`

### 关键决策记录（ADR）
在做重要技术决策时，在 `docs/decisions/` 目录下创建 ADR 文档，格式：
```
# ADR-001: 选择异步模型为 std::async

## 背景
需要支持大规模并发下载任务...

## 决策
选择 std::async + std::future 作为异步基础...

## 后果
优点：...
缺点：...
```

### 插件开发指引
新增协议插件时，请遵循以下步骤：
1. 在 `libs/protocols/plugins/<protocol_name>/` 创建目录
2. 实现 `IProtocolHandler` 接口（定义在 `libs/core/include/falcon/protocol_handler.hpp`）
3. 如需访问其他协议处理器（如包装协议委托下载），实现 `IProtocolHandlerExtension` 接口
4. 在插件目录下创建 `CLAUDE.md` 记录协议特性、依赖库、测试方法
5. 在 `libs/protocols/CMakeLists.txt` 中添加编译选项（可选编译该插件）

**协议委托机制**：
- 包装协议（thunder://、flashget://、qqlink://）应实现 `IProtocolHandlerExtension`
- 通过 `set_protocol_registry()` 获取 `ProtocolRegistry` 引用
- 使用 `delegateDownload()` 将解析后的真实 URL 委托给对应协议处理器

### 踩坑速查（跨批次通用教训索引）

一行一条，括号里的日期是 `changelog/` 中记载全文的条目日期。新教训仍写进归档条目；只有跨批次通用的才在这里加一行，上限 40 行，满了先淘汰被取代的旧行。

**测试结果可信度**
- CI「全绿」先核对测试数量或 `--no-tests=error`——绿得异常快（40s 级）的 job 可能只验证了编译。（2026-09-24）
- 改源码后全量重建；「单跑绿 / 全量红」先确认跑的不是旧二进制（旧 checksum 对象会整体替换 gcda，共享该 TU 的二进制都要重建）。（2026-09-14、2026-09-20、2026-10-08）
- 压测循环的 grep 必须容忍 `\n[  FAILED  ]`，失败轮保留完整日志——尾部摘要行不含断言消息。（2026-09-22、2026-10-12）
- gtest 输出走 stdout 全缓冲，挂死时 `[ PASSED ]` 永不落盘：用「超时 + 日志停滞 + 进程存活」判定挂死。（2026-09-20）
- 「本机不复现」≠「无缺陷」：<200ms 的竞速快机恒不命中，机制闭环（CI 日志 ↔ 代码逐条对上）优先于压测证明；用门闩服务器把窗口钉成确定性时序。（2026-09-22）
- 同一竞速在不同平台暴露为不同断言失败，定稿前两种形态都要见过；「拉长窗口」治不了引擎内部执行序竞速。（2026-09-22）
- 锚定单次事件（注入已命中 / 挂起已发生）用计数锚，不用固定 sleep；sleep 只适合锚「挂起稳定窗」。（2026-09-20）
- 「单跑恒绿 + 全量崩」先查前序测试留下的全局 / 线程态（detached 线程滞后感染，崩点不指向根因），gdb attach 拿栈最快。（2026-10-01）
- 断言失败先核对观测点契约与枚举定义表，再下「产品缺陷」结论。（2026-09-20、2026-09-21、2026-09-23）

**测试基建**
- 修了共享头 ≠ 修了同类基建：同族测试服务器逐份核对（SIGPIPE 免疫、detached 连接线程）。（2026-09-24、2026-10-01）
- 会被客户端 abort 的回环服务器必须进程级 `signal(SIGPIPE, SIG_IGN)`——macOS 对 SIGPIPE 进程级投递，线程屏蔽不够。（2026-09-24）
- 顺序敏感断言只对唯一 rank 合法；同 rank 多元素用集合断言（`qsort` 不稳定，glibc 保序是运气）。（2026-09-24）
- `std::filesystem::remove` / `std::remove` 对空目录也成功：清理「自己创建的文件」必须 `is_regular_file` 守卫。（2026-09-19）
- 测试服务器解析 HTTP 头名大小写不敏感；accept 缓冲用 `sockaddr_storage`。（2026-09-19、2026-09-20）
- 写用例前先「网内对照」：同二进制既有用例 grep + `git log -S`，防近重复；「测试只增不减」按净用例数核对。（2026-09-23）

**覆盖率测量**
- GCC 15 gcov 传对象文件（`cd <objdir> && gcov -b foo.cpp.o`）；重生成前先删旧 `.gcov`，残留会冒充新结果。（2026-09-22、2026-10-12）
- 删源文件 / `git mv` 后清 build 树的旧 gcno 与旧 target 目录（`CMakeFiles/<old_target>.dir/`）；无 gcda 的对象 gcov 静默报全零冒充 miss。（2026-09-23、2026-09-28）
- 流程固定：`build-cov` 全量重建 → 清该树 gcda → 全量 ctest → gcovr；铁账统计放最后。（2026-09-19、2026-09-20）
- 矿点先证伪再写用例：「上游有守卫的下游分支」「上游已验证的不变式」结构性不可达，读上游源码或最小程序实证。（2026-09-22、2026-09-23）
- 测试文件归属哪个 target 用对象路径核实；单对象 gcov 与 gcovr 合并口径不可混用。（2026-09-22）

**构建与资源**
- 编译绿 ≠ 资源在：`qt_add_resources` 必须在 `add_executable` 之后调用；`.rc/.m/.mm` 在未 `enable_language` 时被 CMake 静默忽略；QSS `image:` 加载失败只是 WARNING。验收靠探针程序（`QDir(":/")` 递归）或像素级扫描，`rcc --list` 只列磁盘路径。（2026-09-17、2026-09-28、2026-10-04）
- 手抄长串（hex / base64 / target 名）必错：程序生成 + 字节级判等。（2026-09-19、2026-09-24、2026-09-29）
- e2e spawn 的全部二进制都要重建，留旧二进制会得到假红。（2026-10-10）
- `file(INSTALL)` 按 mtime 判 up-to-date、不比对内容：安装覆盖用排除法，不靠先后覆盖。（2026-10-13）
- vendored 库在 MSVC 失败先怀疑 POSIX 假设；`#ifndef _WIN32` ≠ 「POSIX 全集」，写平台门控前核实设施覆盖面。（2026-09-24）

**引擎并发与发布**
- 终态收口语义跨入口对等（pause / cancel 都投清扫且带 cutoff）；同 id 重注入靠纪元隔离，纪元守卫用方向比较。（2026-09-22）
- 幂等副作用不是无害副作用：跨线程投递以「是否已投递」判断；迟到的清扫要带投递时刻。（2026-09-21）
- 发布边做双源判定：文件系统状态（成品在位）+ 内存状态字，「改名先于状态翻转」的窗口真实存在。（2026-10-12）
- 摘事件前校验 `socket_command_map_[fd] == 本命令 id`（fd-keyed 表；`socket_wait_map_` 是 CommandId-keyed，不能用来判归属）。（2026-10-12）
- 发布改名统一走 `falcon/protocols/fs_rename.hpp` 的重试 helper（Windows sharing violation 是 transient）。（2026-10-11）
- 在 `namespace falcon::protocols` 内引入新 `protocols::detail` 实体的头，会俘获同 TU 的裸 `detail::` 查找——先 grep 核对。（2026-10-11）

---

## 目录结构说明

```
falcon/                              # 项目根目录
├── CMakeLists.txt                   # 根 CMake 配置（管理所有子项目）
├── LICENSE                          # Apache 2.0 许可证
├── README.md                        # 项目介绍（面向用户）
├── CLAUDE.md                        # 本文件（面向 AI 与开发者）
├── todo.md                          # 重构任务跟踪
├── changelog/                       # 各 CLAUDE.md「变更记录」归档（按月分文件，见 changelog/README.md）
├── .gitignore                       # Git 忽略规则
├── .clang-format                    # 代码格式化配置
├── .github/
│   └── workflows/                   # CI/CD 配置
│
├── libs/                            # 可独立构建/发布的 C++ 库（4 个；对应 ports/ 中的包名）
│   ├── core/                        # 核心下载引擎库（包名 libfalcon-core）
│   │   ├── CMakeLists.txt           # Target: falcon_core / Falcon::core
│   │   ├── CLAUDE.md
│   │   ├── include/falcon/          # 公共 API 头文件
│   │   │   ├── download_engine.hpp
│   │   │   ├── task_manager.hpp
│   │   │   ├── protocol_handler.hpp
│   │   │   ├── protocol_handler_extension.hpp  # 协议扩展接口
│   │   │   ├── event_dispatcher.hpp
│   │   │   ├── exceptions.hpp
│   │   │   └── version.hpp
│   │   ├── src/                     # 核心库实现
│   │   └── tests/                   # 核心库测试
│   │
│   ├── protocols/                   # 协议实现库（包名 libfalcon-protocols）
│   │   ├── CMakeLists.txt           # Target: falcon_protocols / Falcon::protocols
│   │   ├── include/falcon/
│   │   ├── src/                     # DownloadEngineV2, SegmentDownloader 等
│   │   ├── plugins/                 # 协议插件
│   │   │   ├── http/                # HTTP/HTTPS (libcurl)
│   │   │   ├── ftp/                 # FTP
│   │   │   ├── bittorrent/          # BitTorrent/Magnet
│   │   │   │   ├── bencode.cpp/hpp  # B 编码实现
│   │   │   │   ├── dht_node.cpp/hpp # DHT 路由节点
│   │   │   │   └── pex_protocol.cpp/hpp  # PEX 扩展协议
│   │   │   ├── thunder/             # 迅雷协议
│   │   │   ├── ed2k/                # ED2K 电驴
│   │   │   ├── hls/                 # HLS/DASH 流媒体
│   │   │   └── ...                  # 其他协议
│   │   └── tests/
│   │
│   ├── storage/                     # 对象存储库（包名 libfalcon-storage）
│   │   ├── CMakeLists.txt           # Target: falcon_storage / Falcon::storage
│   │   ├── include/falcon/
│   │   ├── src/                     # ResourceBrowser 等
│   │   ├── plugins/                 # 存储插件
│   │   │   ├── s3/                  # Amazon S3
│   │   │   ├── oss/                 # 阿里云 OSS
│   │   │   ├── cos/                 # 腾讯云 COS
│   │   │   ├── kodo/                # 七牛云
│   │   │   └── upyun/               # 又拍云
│   │   └── tests/
│   │
│   ├── drives/                      # 网盘与云存储库（包名 libfalcon-drives）
│   │   ├── CMakeLists.txt           # Target: falcon_drives / Falcon::drives
│   │   ├── include/falcon/
│   │   ├── src/                     # CloudStoragePlugin, ConfigManager 等
│   │   └── tests/
│   │
├── apps/                            # 可执行程序与 UI
│   ├── cli/                         # CLI 命令行工具
│   │   ├── CMakeLists.txt
│   │   ├── CLAUDE.md
│   │   ├── completion/              # bash/fish/zsh 补全脚本
│   │   ├── src/
│   │   └── tests/
│   │
│   ├── daemon/                      # 后台守护进程
│   │   ├── CMakeLists.txt
│   │   ├── CLAUDE.md
│   │   ├── src/
│   │   └── tests/
│   │
│   ├── swarmd/                      # P2SP Rendezvous Service（阶段 0）
│   │   ├── CMakeLists.txt
│   │   ├── CLAUDE.md
│   │   ├── src/                     # common(协议/密码学) + rdv + client + main
│   │   └── tests/                   # unit/loopback/client/e2e 四 target
│   │
│   ├── desktop/                     # Qt6 桌面应用
│   │   ├── CMakeLists.txt
│   │   ├── CLAUDE.md
│   │   └── README.md
│   │
│   └── browser_extension/           # 浏览器扩展
│
├── cmake/                           # CMake 辅助模块
│   ├── FindLibcurl.cmake
│   ├── FindLibtorrent.cmake
│   ├── CodeCoverage.cmake
│   └── CompilerWarnings.cmake
│
├── third_party/                     # 第三方依赖（如使用 submodule）
│   └── README.md                    # 依赖说明（或使用 vcpkg）
│
├── docs/                            # VitePress 文档（源在根目录，无 src/ 子目录）
│   ├── .vitepress/                  # VitePress 配置与主题
│   ├── guide/                       # 用户指南
│   ├── developer/                   # 开发者文档（架构 / P2SP / MCP / 打包）
│   └── design/ui-next/              # 25 屏交互原型（含导出图，非文档模块）
│
├── examples/                        # 使用示例
│   ├── simple_download.cpp          # 基础下载示例
│   ├── batch_download.cpp           # 批量下载示例
│   └── CMakeLists.txt
│
└── .claude/
    └── index.json                   # AI 扫描索引（自动生成）
```

---

## 配置文件说明

### CMake 配置选项
```cmake
# 用户可配置选项
option(FALCON_BUILD_TESTS "构建测试" ON)
option(FALCON_BUILD_EXAMPLES "构建示例" ON)
option(FALCON_BUILD_CLI "构建 CLI 工具" ON)
option(FALCON_BUILD_DAEMON "构建 Daemon 服务" ON)

# 插件开关
option(FALCON_ENABLE_HTTP "启用 HTTP/HTTPS 插件" ON)
option(FALCON_ENABLE_FTP "启用 FTP 插件" ON)
option(FALCON_ENABLE_BITTORRENT "启用 BitTorrent 插件" OFF)

# 依赖管理
option(FALCON_USE_SYSTEM_LIBS "使用系统库而非 vcpkg" OFF)
option(FALCON_USE_STATIC_LIBS "静态链接依赖库" OFF)
```

### 运行时配置
CLI 程序支持配置文件（用户级 `~/.config/falcon/config.json` 与系统级
`/etc/falcon/config.json`，命令行显式参数优先）。全部字段见
`apps/cli/src/config_loader.cpp`，常用字段示例：
```json
{
  "max_connections": 4,
  "max_concurrent_downloads": 5,
  "timeout_seconds": 60,
  "max_retries": 5,
  "min_segment_size": 1048576,
  "resume_enabled": true,
  "verify_ssl": true,
  "user_agent": "Falcon/1.0",
  "proxy": "http://127.0.0.1:7890",
  "default_download_dir": "~/Downloads",
  "log_level": "info"
}
```

Daemon 配置文件（默认 `~/.config/falcon/daemon.json`，或 `--conf-path` 显式指定）：
```json
{
  "rpc": {
    "enabled": true,
    "host": "127.0.0.1",
    "port": 6800,
    "secret": "YOUR_TOKEN",
    "allow_origin_all": false
  },
  "daemon": {
    "run_as_daemon": false,
    "pid_file": "/var/run/falcon-daemon.pid",
    "working_dir": "/var/lib/falcon",
    "log_file": "/var/log/falcon/daemon.log"
  },
  "storage": {
    "task_db_path": "/var/lib/falcon/tasks.db"
  },
  "download": {
    "max_concurrent_tasks": 5,
    "max_overall_speed_limit": 0
  }
}
```

优先级：命令行显式参数 > 配置文件 > 内置默认值；`--no-conf` 跳过加载。
SIGHUP 重载：`rpc.secret`/`allow_origin_all` 与 `download` 节立即生效，
监听/存储/守护化项需重启。

---

## 下一步开发计划

### ✅ 第一阶段（已完成）
1. **核心库架构**
   - ✅ 任务管理器（TaskManager）
   - ✅ 下载引擎核心（DownloadEngine）
   - ✅ 插件系统框架（ProtocolRegistry）
   - ✅ 公共接口（IProtocolHandler）
   - ✅ 协议扩展接口（IProtocolHandlerExtension）

2. **HTTP/HTTPS 插件**
   - ✅ 基于 libcurl 实现
   - ✅ 支持断点续传、分块下载
   - ✅ HTTPS/TLS 支持（OpenSSL）
   - ✅ HTTP 分块传输编码解析

3. **协议支持**
   - ✅ HTTP/HTTPS
   - ✅ FTP/FTPS
   - ✅ BitTorrent/Magnet（含 DHT/PEX）
   - ✅ ED2K（电驴）
   - ✅ Thunder（迅雷）
   - ✅ FlashGet（快车）
   - ✅ QQDL（QQ 旋风）
   - ✅ HLS/DASH 流媒体

4. **高级下载特性**
   - ✅ 多线程分块下载（SegmentDownloader）
   - ✅ 协议委托机制
   - ✅ 任务暂停/恢复/取消

### 🔄 第二阶段（进行中）
1. **Daemon 服务**
   - ✅ HTTP RPC 服务器
   - ✅ Falcon RPC（原生任务管理，含查询回落、批量控制、会话管理）
   - ✅ 任务持久化（SQLite：状态/进度落库、停机保存、重启恢复）
   - ✅ 事件流订阅（同端口 WebSocket 推送 Falcon 状态通知 + 进度通知）
   - ✅ 配置文件加载（daemon.json，CLI > 文件 > 默认值）

2. **桌面应用（Qt6）**
   - ✅ 迅雷风格 UI
   - ✅ 任务列表（表格/网格视图）
   - ✅ 系统托盘集成
   - ✅ 主题切换（亮色/暗色）
   - ✅ 云存储浏览（S3/OSS/COS）
   - ✅ 资源搜索集成
   - ✅ Daemon 通信（Falcon 原生 JSON-RPC 后端 + 进程内引擎双后端；
     WebSocket 事件流驱动刷新，轮询兜底）

3. **测试与文档**
   - 🔄 单元测试覆盖率提升
   - 🔄 集成测试补充
   - ✅ API 文档更新

### 📋 第三阶段（规划中）
1. **更多协议支持**
   - 🔄 网盘直链解析（百度/阿里云盘/夸克等；需用户点名目标网盘与接入方式）
   - ✅ WebDAV 协议（storage 浏览器插件 + 云盘页下载经 URL 走 HTTP 数据面，2026-10 前落地）
   - ✅ SFTP 协议（protocols 插件 libssh2 真实实现 + known_hosts 验证 + 真实 sshd 走查，2026-10-01）

2. **完善桌面应用**
   - 📋 设置页面完善
   - 📋 下载规则管理
   - 📋 任务调度功能

3. **发布准备**
   - 📋 多平台安装包
   - 📋 用户手册
   - 📋 性能优化

---

**文档维护**：每次架构调整、模块新增、重要功能开发时，请更新本文件对应章节，并在 `changelog/<YYYY-MM>.md` 顶部添加条目（本文件不写条目，约定见顶部「变更记录」段）。
