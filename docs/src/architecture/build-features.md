# 构建特性矩阵

Falcon 的模块和协议能力由 CMake 选项、依赖发现和 target 链接共同决定。文档、测试和发行说明都应以构建结果为准，不应只看源码中是否存在某个插件目录。

## 顶层构建开关

| 选项 | 默认值 | 影响 |
|------|--------|------|
| `FALCON_BUILD_TESTS` | `ON` | 启用各模块测试 |
| `FALCON_BUILD_EXAMPLES` | `ON` | 构建 `examples/` |
| `FALCON_BUILD_CLI` | `ON` | 构建 `falcon-cli` |
| `FALCON_BUILD_DAEMON` | `ON` | 构建 `falcon-daemon` |
| `FALCON_BUILD_MARKET_UPDATER` | `ON` | 独立插件更新程序 |
| `FALCON_BUILD_SWARMD` | `ON` | 依赖 Daemon 构建 |
| `FALCON_BUILD_ACCOUNTD` | `OFF` | Linux 账号服务 |
| `FALCON_BUILD_DESKTOP` | `ON` | 构建 Qt6 桌面端 |
| `FALCON_USE_SYSTEM_LIBS` | `OFF` | 使用系统库而不是 vcpkg |
| `FALCON_USE_STATIC_LIBS` | `OFF` | 静态链接依赖 |
| `FALCON_ENABLE_COVERAGE` | `OFF` | 启用覆盖率 |
| `FALCON_ENABLE_SANITIZERS` | `OFF` | 启用 ASan/UBSan |

## 协议 feature

| 选项 | 默认值 | 主要依赖 | 说明 |
|------|--------|----------|------|
| `FALCON_ENABLE_HTTP` | `ON` | libcurl | HTTP/HTTPS handler |
| `FALCON_ENABLE_FTP` | `ON` | libcurl | FTP handler |
| `FALCON_ENABLE_BITTORRENT` | `ON` | OpenSSL；检测到时使用 libtorrent-rasterbar | 启用 BitTorrent handler；缺少 libtorrent 时使用受限/实验实现，不等同于完整 libtorrent 数据面 |
| `FALCON_ENABLE_SFTP` | `ON` | libssh2 | 按依赖启用 |
| `FALCON_ENABLE_WEBDAV` | `ON` | libcurl | WebDAV 传输，独立于目录浏览 |
| `FALCON_ENABLE_METALINK` | `ON` | 仓内实现及其构建依赖 | Metalink handler |
| `FALCON_ENABLE_THUNDER` | `ON` | 协议实现 | Thunder handler |
| `FALCON_ENABLE_QQDL` | `ON` | 协议实现 | QQDL handler |
| `FALCON_ENABLE_FLASHGET` | `ON` | 协议实现 | FlashGet handler |
| `FALCON_ENABLE_ED2K` | `OFF` | 协议实现 | ED2K handler |
| `FALCON_ENABLE_HLS` | `OFF` | 可选 JSON/媒体处理能力 | HLS/DASH handler |

如果启用了 feature 但依赖缺失，CMake 可能会打印 warning 并强制关闭该 feature。

## Storage/Drives feature

| 选项 | 默认值 | 说明 |
|------|--------|------|
| `FALCON_ENABLE_RESOURCE_BROWSER` | `ON` | 对象存储和远端资源浏览 |
| `FALCON_ENABLE_CLOUD_STORAGE` | `ON` | 云存储 provider 相关能力 |
| `FALCON_ENABLE_RESOURCE_SEARCH` | `ON` | 资源搜索 |
| `FALCON_ENABLE_CONFIG_MANAGER` | `ON` | 加密配置管理，依赖 SQLite3 |

这些选项控制 `libfalcon-storage` 和 `libfalcon-drives` 的能力范围。上层应用是否暴露 UI 或命令，还取决于应用层是否链接并调用相关 API。

## Daemon 依赖

`falcon-daemon` 有两个关键依赖：

| 依赖 | 作用 |
|------|------|
| `nlohmann_json` | JSON-RPC 必需。缺失时 daemon target 会被跳过 |
| `SQLite3` | 任务持久化。缺失时 storage 子 target 和持久化能力关闭 |

Daemon 的实际协议集合由它装配的下载引擎和本次构建启用的 handler 决定。不要从某一个 RPC target 的链接关系推断 daemon 功能；检查 CMake summary 和运行时能力。

## Desktop 依赖

桌面端依赖 Qt6：

| Qt 组件 | 作用 |
|---------|------|
| `Qt6::Core` | Qt 基础设施 |
| `Qt6::Widgets` | 桌面 UI |
| `Qt6::Network` | 本地 IPC 和网络辅助 |
| `Qt6::Concurrent` | 并发辅助 |
| `Qt6::Svg`、`Qt6::Multimedia`、Qt6Keychain | 图形、媒体和凭据集成 |
| `Qt6::LinguistTools` | 可选翻译工具 |

桌面端存在本地引擎 backend 和远程 daemon backend。其实际链接库随构建配置变化；不要把某一种 backend 的依赖图当成所有桌面运行模式的调用路径。

## 推荐构建组合

开发常用：

```bash
cmake -B build -S . \
  -DCMAKE_BUILD_TYPE=Debug \
  -DFALCON_BUILD_TESTS=ON \
  -DFALCON_ENABLE_SANITIZERS=ON
```

最小 CLI：

```bash
cmake -B build-cli -S . \
  -DFALCON_BUILD_TESTS=OFF \
  -DFALCON_BUILD_EXAMPLES=OFF \
  -DFALCON_BUILD_DAEMON=OFF \
  -DFALCON_BUILD_DESKTOP=OFF
```

启用 BT 的完整构建：

```bash
cmake -B build-bt -S . \
  -DFALCON_ENABLE_BITTORRENT=ON
```

如果 OpenSSL 未被 CMake 正确发现，BT feature 会被关闭，应先解决依赖发现问题。

## 判断功能是否可用

建议按以下顺序确认：

1. 查看 CMake 配置日志中的 feature summary。
2. 检查 `CMakeCache.txt` 中 `FALCON_ENABLE_*` 的最终值。
3. 运行程序并调用 `DownloadEngine::get_supported_protocols()`。
4. 对协议 URL 调用 `DownloadEngine::is_url_supported(url)`。

不要只依据源码目录存在与否判断功能可用。
