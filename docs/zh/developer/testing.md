# 测试指南

本文档说明当前仓库中的测试组织方式，以及编写测试时应遵循的接口口径。

## 测试目录

```text
libs/core/tests/
libs/protocols/tests/
libs/storage/tests/
libs/drives/tests/
apps/daemon/tests/
```

这些库下目前主要包含：

- `unit/`
- `integration/`
- `performance/`

## 构建测试

推荐使用 vcpkg manifest 构建测试。仓库根目录的 `vcpkg.json` 已声明 `gtest`，使用 vcpkg toolchain 配置时会自动安装测试依赖。

```bash
export VCPKG_ROOT=/path/to/vcpkg
cmake -B build-vcpkg-core -S . \
  -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
  -DVCPKG_TARGET_TRIPLET=x64-linux \
  -DFALCON_BUILD_TESTS=ON \
  -DFALCON_BUILD_DESKTOP=OFF \
  -DFALCON_BUILD_DAEMON=OFF \
  -DFALCON_BUILD_CLI=OFF \
  -DFALCON_BUILD_EXAMPLES=OFF \
  -DFALCON_ENABLE_RESOURCE_BROWSER=OFF \
  -DFALCON_ENABLE_CLOUD_STORAGE=OFF \
  -DFALCON_ENABLE_RESOURCE_SEARCH=OFF \
  -DFALCON_ENABLE_CONFIG_MANAGER=OFF

cmake --build build-vcpkg-core --target falcon_core_tests falcon_split_tests -j4
```

核心库最小稳定面验证：

```bash
./build-vcpkg-core/bin/falcon_core_tests --gtest_brief=1
./build-vcpkg-core/bin/falcon_split_tests --gtest_brief=1
```

当前已验证结果：

- `falcon_core_tests`: 384 个测试通过
- `falcon_split_tests`: 10 个测试通过

如果使用系统依赖而不是 vcpkg：

```bash
cmake -B build -S . -DCMAKE_BUILD_TYPE=Debug -DFALCON_BUILD_TESTS=ON
cmake --build build
ctest --test-dir build --output-on-failure
```

裸 CMake 配置不会自动从 vcpkg manifest 安装依赖。如果本机没有预装 `GTest`，当前仓库会直接跳过各测试目录，不再自动通过 `FetchContent` 联网拉取依赖。

常见安装方式：

```bash
# macOS (Homebrew)
brew install googletest

# Ubuntu / Debian
sudo apt-get install libgtest-dev
```

安装完成后，重新执行上面的 CMake 配置与构建命令。

## Windows MSVC 构建环境

MSVC 依赖 Visual Studio 开发环境提供标准头文件和 Windows SDK 的 include 路径。如果构建报错找不到 `stdbool.h` 或其他标准头文件，应先检查当前 shell 环境：

```powershell
$env:INCLUDE
Test-Path 'C:\Program Files\Microsoft Visual Studio\18\Enterprise\VC\Tools\MSVC\14.51.36231\include\stdbool.h'
```

如果 `INCLUDE` 为空，说明当前 PowerShell 没有初始化 Visual Studio 开发环境。请打开 **Developer PowerShell for VS 2026**，或者在当前 shell 中执行：

```powershell
& 'C:\Program Files\Microsoft Visual Studio\18\Enterprise\Common7\Tools\Launch-VsDevShell.ps1' -Arch amd64
cmake -B build-msvc -S .
cmake --build build-msvc --config Release
```

Visual Studio 版本、安装版本或架构不同时，按本机实际路径调整。初始化环境后，应重新配置已有的构建目录，让 CMake 记录正确的编译器环境。

## 编写测试时的接口基线

当前公开接口应以这些符号为准：

- `DownloadEngine::add_task()`
- `DownloadEngine::start_task()`
- `DownloadEngine::pause_task()`
- `DownloadEngine::resume_task()`
- `DownloadEngine::cancel_task()`
- `DownloadTask::status()`
- `DownloadTask::id()`

不要再以 `startDownload()`、`loadPlugin()`、`getStatus()` 作为新测试样例的默认写法。

## 基本示例

```cpp
#include <gtest/gtest.h>
#include <falcon/download_engine.hpp>

TEST(DownloadEngineTest, CreateInstance) {
    falcon::DownloadEngine engine;
    EXPECT_GE(engine.get_total_task_count(), 0u);
}

TEST(DownloadEngineTest, AddTaskWithSupportedUrl) {
    falcon::DownloadEngine engine;
    auto task = engine.add_task("https://example.com/file.zip");
    EXPECT_NE(task, nullptr);
}
```

## 测试固件

```cpp
class DownloadEngineTest : public ::testing::Test {
protected:
    void SetUp() override {
        engine_ = std::make_unique<falcon::DownloadEngine>();
    }

    std::unique_ptr<falcon::DownloadEngine> engine_;
};

TEST_F(DownloadEngineTest, AddedTaskStartsAsPending) {
    auto task = engine_->add_task("https://example.com/file.zip");
    ASSERT_NE(task, nullptr);
    EXPECT_EQ(task->status(), falcon::TaskStatus::Pending);
}
```

## 参数化测试

```cpp
class ProtocolSupportTest : public ::testing::TestWithParam<std::string> {
protected:
    falcon::DownloadEngine engine_;
};

TEST_P(ProtocolSupportTest, UrlSupportCheck) {
    EXPECT_TRUE(engine_.is_url_supported(GetParam()));
}

INSTANTIATE_TEST_SUITE_P(
    CommonProtocols,
    ProtocolSupportTest,
    ::testing::Values(
        "https://example.com/file.zip",
        "http://example.com/file.zip",
        "ftp://ftp.example.com/file.zip"
    )
);
```

## 集成测试建议

集成测试更适合验证：

- 真实 URL 路由是否命中正确处理器
- 下载任务从 `Pending` 到 `Completed` 的流转
- 断点续传和输出路径行为
- 并发任务数量与全局限制

示例：

```cpp
TEST(DownloadEngineIntegration, AddThenStartTask) {
    falcon::DownloadEngine engine;
    falcon::DownloadOptions options;
    options.output_directory = "/tmp/falcon-test";

    auto task = engine.add_task("http://localhost:8080/test.zip", options);
    ASSERT_NE(task, nullptr);

    EXPECT_TRUE(engine.start_task(task->id()));
    task->wait();

    EXPECT_TRUE(
        task->status() == falcon::TaskStatus::Completed ||
        task->status() == falcon::TaskStatus::Failed);
}
```

## 覆盖率

```bash
cmake -B build -S . \
  -DCMAKE_BUILD_TYPE=Debug \
  -DFALCON_BUILD_TESTS=ON \
  -DFALCON_ENABLE_COVERAGE=ON

cmake --build build
ctest --test-dir build
```

## 最佳实践

- 为公共头文件中的真实接口写测试，不要围绕历史设计稿扩展新样例。
- 优先测试稳定行为：状态迁移、URL 支持判断、输出路径、并发限制。
- 需要网络的测试应尽量使用本地测试服务器或夹具，避免外网不稳定。
- 当插件默认关闭时，测试应明确设置对应的构建开关前提。
