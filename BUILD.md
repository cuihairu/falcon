# 从源码构建 Falcon

仓库根项目要求 CMake 3.15 或更新版本及支持 C++17 的工具链。具体依赖由启用的目标决定。先检查 [根项目选项](CMakeLists.txt)、[依赖清单](vcpkg.json)和[多平台 CI 配置](.github/workflows/cmake-multi-platform.yml)。下例在仓库根目录运行。

## 命令行与测试

使用已安装且可被 CMake 找到的依赖时，可先关闭桌面端，单独构建 CLI 和核心测试。HTTP 需要可用的 libcurl，测试需要 GoogleTest。Qt 只在构建相应目标时需要。

```sh
cmake -S . -B build-cli -DCMAKE_BUILD_TYPE=Release -DFALCON_BUILD_DESKTOP=OFF -DFALCON_BUILD_CLI=ON -DFALCON_BUILD_TESTS=ON
cmake --build build-cli --config Release --target falcon-cli falcon_core_tests
ctest --test-dir build-cli -C Release -N
```

上面的 `-N` 仅枚举测试。运行整个已配置套件前先构建全部测试目标。旧版 CTest 若不支持 `--test-dir`，请在构建目录内运行。

```sh
cmake --build build-cli --config Release
ctest --test-dir build-cli -C Release --output-on-failure
```

## vcpkg 和桌面端

先按所用平台安装 vcpkg 并设置 VCPKG_ROOT，首次配置就传入工具链文件。若 Qt 使用独立安装包，也可通过 CMAKE_PREFIX_PATH 指向对应架构的 Qt 前缀。桌面需要 Qt6 Core、Widgets、Network、Concurrent、Svg、Multimedia 和 Qt6Keychain，详情见[桌面构建定义](apps/desktop/CMakeLists.txt)。

Linux / macOS shell

```sh
cmake -S . -B build-qt -DCMAKE_BUILD_TYPE=Release -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DFALCON_BUILD_DESKTOP=ON
cmake --build build-qt --config Release --target falcon-desktop
```

Windows PowerShell（使用匹配的 MSVC 和 Qt 工具链）

```powershell
cmake -S . -B build-qt "-DCMAKE_TOOLCHAIN_FILE=$env:VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" -DFALCON_BUILD_DESKTOP=ON
cmake --build build-qt --config Release --target falcon-desktop
```

## 配置、安装与排查

- 单配置生成器使用 `CMAKE_BUILD_TYPE`，多配置生成器使用 `--config`。二进制通常位于构建目录的 `bin` 或 `bin/Release`。更换生成器、工具链或目标架构时使用新构建目录。
- [构建开关](docs/src/architecture/build-features.md)以根项目为准。默认请求构建的功能可能因依赖缺失被关闭。核对配置日志、实际生成目标和运行时协议列表。
- 构建全部选定目标后用 `cmake --install build-cli --config Release --prefix ./stage` 验证本地安装。独立 SDK 与整体安装的消费方式见[下载库指南](docs/design/download-libraries.zh.md)。
- 运行测试应记录配置、后端、测试数量与跳过项。历史日志和测试结果见[已完成记录](features.md)，不代表新配置通过。
- [文档站构建](docs/zh/README.md) · [NAS 部署](apps/daemon/docker/README.md) · [发行说明](docs/zh/developer/release.md)
