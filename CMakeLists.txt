cmake_minimum_required(VERSION 3.15)

project(Falcon
    VERSION 0.1.0
    DESCRIPTION "Modern multi-protocol downloader library and tools"
    LANGUAGES CXX
)

# Windows 资源编译（falcon-desktop 的 app.rc：图标 + VERSIONINFO）。
# 不启用 RC 时 .rc 源文件被静默忽略——nightly exe PE 解析实证零资源段
# （图标与版本信息均未编入），此行是接线真正生效的前提。
if(WIN32)
    enable_language(RC)
endif()

# ============================================================================
# 全局设置
# ============================================================================

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# 输出目录
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# 使 IDE 支持文件夹组织
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# ============================================================================
# 用户可配置选项
# ============================================================================

# 构建选项
option(FALCON_BUILD_TESTS "Build tests" ON)
option(FALCON_BUILD_EXAMPLES "Build examples" ON)
option(FALCON_BUILD_CLI "Build CLI tool" ON)
option(FALCON_BUILD_DAEMON "Build daemon service" ON)
option(FALCON_BUILD_MARKET_UPDATER "Build standalone market updater" ON)
# Swarm 目录服务器（P2SP 网络，docs/developer/p2sp-network.md §12 阶段 0）。
# 依赖 FALCON_BUILD_DAEMON=ON（复用 daemon 包的 falcon_ws_protocol /
# falcon_daemon_core）；缺 nlohmann_json 或 OpenSSL 时整包优雅跳过
option(FALCON_BUILD_SWARMD "Build swarm rendezvous service (falcon-swarmd)" ON)
option(FALCON_BUILD_ACCOUNTD "Build Linux account service (falcon-accountd)" OFF)
if(FALCON_BUILD_ACCOUNTD AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(STATUS "Skipping Linux-only falcon-accountd on ${CMAKE_SYSTEM_NAME}")
    set(FALCON_BUILD_ACCOUNTD OFF)
endif()
option(FALCON_BUILD_DESKTOP "Build desktop GUI application" ON)

# 插件开关
option(FALCON_ENABLE_HTTP "Enable HTTP/HTTPS plugin" ON)
option(FALCON_ENABLE_FTP "Enable FTP plugin" ON)
option(FALCON_ENABLE_BITTORRENT "Enable BitTorrent plugin" ON)
option(FALCON_ENABLE_SFTP "Enable SFTP plugin" ON)
option(FALCON_ENABLE_WEBDAV "Enable WebDAV plugin" ON)
option(FALCON_ENABLE_METALINK "Enable Metalink plugin" ON)

# 私有协议插件
# 包装协议常开（todo LINK-001/005/006）：thunder://、qqdl/flashget 历史链接
# 要经桌面/CLI/daemon 共用的任务入口下载，故进默认构建；新包装协议仍按可选。
option(FALCON_ENABLE_THUNDER "Enable Thunder protocol plugin" ON)
option(FALCON_ENABLE_QQDL "Enable QQDL protocol plugin" ON)
option(FALCON_ENABLE_FLASHGET "Enable FlashGet protocol plugin" ON)
option(FALCON_ENABLE_ED2K "Enable ED2K protocol plugin" OFF)
option(FALCON_ENABLE_HLS "Enable HLS/DASH protocol plugin" OFF)
# MED-001: 独立可选的五层媒体契约库；默认关闭，保证基础包无媒体对象/依赖
option(FALCON_ENABLE_MEDIA "Enable layered media streaming contract (MED-001)" OFF)
# interconnect sources any more (identity/pairing/NAT/groups/permissions moved
# to Falcon::connects); the switch now only gates the legacy protocol sources
# and the acceptance drivers that exercise them.


# Storage/Drives 功能开关
option(FALCON_ENABLE_RESOURCE_BROWSER "Enable resource browser functionality" ON)
# Per-provider browser switches（vcpkg feature 映射面，见
# docs/developer/packaging.md §5.2）；仅 RESOURCE_BROWSER
# 生效时有效，默认 ON 保持现行为
option(FALCON_ENABLE_STORAGE_S3 "Enable S3 resource browser" ON)
option(FALCON_ENABLE_STORAGE_OSS "Enable Aliyun OSS resource browser" ON)
option(FALCON_ENABLE_STORAGE_COS "Enable Tencent COS resource browser" ON)
option(FALCON_ENABLE_STORAGE_KODO "Enable Qiniu Kodo resource browser" ON)
option(FALCON_ENABLE_STORAGE_UPYUN "Enable Upyun resource browser" ON)
option(FALCON_ENABLE_STORAGE_SFTP "Enable SFTP resource browser (libssh2)" ON)
option(FALCON_ENABLE_STORAGE_SMB "Enable SMB resource browser (libsmb2)" ON)
option(FALCON_ENABLE_CLOUD_STORAGE "Enable cloud storage plugins" ON)
option(FALCON_ENABLE_RESOURCE_SEARCH "Enable resource search functionality" ON)
option(FALCON_ENABLE_CONFIG_MANAGER "Enable encrypted config manager (SQLite3)" ON)

# 依赖管理
option(FALCON_USE_SYSTEM_LIBS "Use system libraries instead of vcpkg" OFF)
option(FALCON_USE_STATIC_LIBS "Link dependencies statically" OFF)

# 开发选项
option(FALCON_ENABLE_COVERAGE "Enable code coverage" OFF)
option(FALCON_ENABLE_SANITIZERS "Enable sanitizers (ASan, UBSan)" OFF)
# 故障注入点（falcon::detail::inject_failure）：构建测试时自动开启，
# 生产构建（FALCON_BUILD_TESTS=OFF）恒为常量 false，编译器完全消除
option(FALCON_ENABLE_FAILURE_INJECTION "Enable failure injection points" OFF)

# 全局编译定义必须在 add_subdirectory 之前设置，保证所有包一致
# （该宏影响 falcon::detail::injection.hpp 的内联定义，跨 TU 必须同布局）
if(FALCON_ENABLE_FAILURE_INJECTION OR FALCON_BUILD_TESTS)
    add_compile_definitions(FALCON_FAILURE_INJECTION=1)
endif()

# ============================================================================
# 编译器警告与标准
# ============================================================================

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(
        -Wall -Wextra -Wpedantic
        -Wcast-align
        -Wunused
        -Wconversion
        -Wsign-conversion
        -Wformat=2
        # C++ 专属开关按语言限定：vendored C 库（third_party/libmetalink）
        # 编译时这两个选项会产生 "valid for C++/ObjC++ but not for C" 告警
        $<$<COMPILE_LANGUAGE:CXX>:-Wnon-virtual-dtor>
        $<$<COMPILE_LANGUAGE:CXX>:-Woverloaded-virtual>
    )

    # 代码覆盖率支持 (GCC/Clang)
    if(FALCON_ENABLE_COVERAGE)
        add_compile_options(--coverage -g -O0)
        add_link_options(--coverage)
        message(STATUS "Code coverage enabled with flags: --coverage")
    endif()

    if(FALCON_ENABLE_SANITIZERS)
        add_compile_options(-fsanitize=address,undefined)
        add_link_options(-fsanitize=address,undefined)
    endif()
elseif(MSVC)
    add_compile_options(
        /W4
        /permissive-
        /Zc:__cplusplus
        # 源码/执行字符集统一 UTF-8（与 GCC/Clang 默认对齐）。全库中文
        # 注释/字面量无 BOM，MSVC 默认按 locale 代码页解码，zh-CN CP936
        # 双字节配对可吞换行/引号产生 C4819/C2001 类红面
        /utf-8
    )

    # MSVC 不原生支持代码覆盖率，需要使用 OpenCppCoverage 等工具
    if(FALCON_ENABLE_COVERAGE)
        message(WARNING "Code coverage on MSVC requires external tools like OpenCppCoverage")
    endif()
endif()

# ============================================================================
# 依赖查找
# ============================================================================

include(cmake/Dependencies.cmake)

# ============================================================================
# 测试
# ============================================================================

if(FALCON_BUILD_TESTS)
    enable_testing()
    find_package(GTest QUIET)
    if(GTest_FOUND)
        add_executable(falcon_scheduler_tests libs/scheduler/tests/scheduler_test.cpp)
        target_link_libraries(falcon_scheduler_tests PRIVATE Falcon::scheduler GTest::gtest_main)
        include(GoogleTest)
        gtest_discover_tests(falcon_scheduler_tests PROPERTIES LABELS DLC-010)
        add_executable(falcon_scheduler_priority_tests libs/scheduler/tests/priority_test.cpp)
        target_link_libraries(falcon_scheduler_priority_tests PRIVATE Falcon::scheduler GTest::gtest_main)
        gtest_discover_tests(falcon_scheduler_priority_tests PROPERTIES LABELS DLC-011)
        add_executable(falcon_scheduler_concurrency_tests libs/scheduler/tests/concurrency_test.cpp)
        target_link_libraries(falcon_scheduler_concurrency_tests PRIVATE Falcon::scheduler GTest::gtest_main)
        gtest_discover_tests(falcon_scheduler_concurrency_tests PROPERTIES LABELS DLC-012)
        add_executable(falcon_scheduler_cancellation_tests libs/scheduler/tests/cancellation_test.cpp)
        target_link_libraries(falcon_scheduler_cancellation_tests PRIVATE Falcon::scheduler GTest::gtest_main)
        gtest_discover_tests(falcon_scheduler_cancellation_tests PROPERTIES LABELS DLC-013)
        add_executable(falcon_scheduler_retry_tests libs/scheduler/tests/retry_test.cpp)
        target_link_libraries(falcon_scheduler_retry_tests PRIVATE Falcon::scheduler GTest::gtest_main)
        gtest_discover_tests(falcon_scheduler_retry_tests PROPERTIES LABELS DLC-014)
        add_executable(falcon_scheduler_shutdown_tests libs/scheduler/tests/shutdown_test.cpp)
        target_link_libraries(falcon_scheduler_shutdown_tests PRIVATE Falcon::scheduler GTest::gtest_main)
        gtest_discover_tests(falcon_scheduler_shutdown_tests PROPERTIES LABELS DLC-015)

        # DLC-070：connects 独立入口生命周期回归。
        add_executable(falconnects_tests libs/connects/tests/connects_test.cpp)
        target_link_libraries(falconnects_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_tests PROPERTIES LABELS DLC-070)

        # DLC-071：设备身份与设备目录（内部模块测试用 PRIVATE include 路径）。
        add_executable(falconnects_identity_tests libs/connects/tests/identity_test.cpp)
        target_include_directories(falconnects_identity_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/connects/src)
        target_link_libraries(falconnects_identity_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_identity_tests PROPERTIES LABELS DLC-071)

        # DLC-072：设备发现与候选端点管理。
        add_executable(falconnects_discovery_tests libs/connects/tests/discovery_test.cpp)
        target_link_libraries(falconnects_discovery_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_discovery_tests PROPERTIES LABELS DLC-072)

        # DLC-073：无账号配对与信任建立。
        add_executable(falconnects_pairing_tests libs/connects/tests/pairing_test.cpp)
        target_link_libraries(falconnects_pairing_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_pairing_tests PROPERTIES LABELS DLC-073)

        # DLC-074：设备通道与直接连接回环。
        add_executable(falconnects_channel_tests libs/connects/tests/channel_test.cpp)
        target_link_libraries(falconnects_channel_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_channel_tests PROPERTIES LABELS DLC-074)

        # DLC-075：NAT 探测与中继回退。
        add_executable(falconnects_nat_tests libs/connects/tests/nat_test.cpp)
        target_link_libraries(falconnects_nat_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_nat_tests PROPERTIES LABELS DLC-075)

        # DLC-076：组成员与撤销传播。
        add_executable(falconnects_group_tests libs/connects/tests/group_test.cpp)
        target_link_libraries(falconnects_group_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_group_tests PROPERTIES LABELS DLC-076)

        # DLC-077：能力授权与权限同步。
        add_executable(falconnects_permission_tests libs/connects/tests/permission_test.cpp)
        target_link_libraries(falconnects_permission_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_permission_tests PROPERTIES LABELS DLC-077)

        # DLC-090：受授权的单区间代取。
        add_executable(falconnects_delegation_tests libs/connects/tests/delegation_test.cpp)
        target_link_libraries(falconnects_delegation_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_delegation_tests PROPERTIES LABELS DLC-090)

        # DLC-091：代取租约过期与续期。
        add_executable(falconnects_delegation_renewal_tests libs/connects/tests/delegation_renewal_test.cpp)
        target_link_libraries(falconnects_delegation_renewal_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_delegation_renewal_tests PROPERTIES LABELS DLC-091)

        # DLC-092：代取结果去重。
        add_executable(falconnects_fetch_result_tests libs/connects/tests/fetch_result_test.cpp)
        target_link_libraries(falconnects_fetch_result_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_fetch_result_tests PROPERTIES LABELS DLC-092)

        # DLC-093：崩溃后租约失效与未持久化区间重派。
        add_executable(falconnects_fetch_recovery_tests libs/connects/tests/fetch_recovery_test.cpp)
        target_link_libraries(falconnects_fetch_recovery_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_fetch_recovery_tests PROPERTIES LABELS DLC-093)

        # DLC-094：协作收益与降级评估（计时模型默认 opt-in）。
        add_executable(falconnects_collaboration_tests libs/connects/tests/collaboration_benchmark_test.cpp)
        target_link_libraries(falconnects_collaboration_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_collaboration_tests PROPERTIES LABELS DLC-094)

        add_executable(falcon_sdk_c_abi_tests
            libs/download/tests/sdk_c_abi_test.cpp)
        target_link_libraries(falcon_sdk_c_abi_tests PRIVATE Falcon::download GTest::gtest_main)
        gtest_discover_tests(falcon_sdk_c_abi_tests PROPERTIES LABELS MOB-006)

        add_executable(falcon_download_tests
            libs/download/tests/default_download_test.cpp
            libs/download/tests/output_factory_test.cpp
            libs/download/tests/per_engine_provider_test.cpp
            libs/download/tests/segment_bitmap_store_test.cpp)
        target_include_directories(falcon_download_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/protocols/tests/unit)
        target_link_libraries(falcon_download_tests PRIVATE Falcon::download GTest::gtest_main)
        gtest_discover_tests(falcon_download_tests
            TEST_FILTER "*-DownloadConfiguredFactory106aTest.*:OutputFactory106d.*:PullSourcePerEngine106bTest.*:SegmentBitmapStore106cTest.*"
            PROPERTIES LABELS DLC-080)
        gtest_discover_tests(falcon_download_tests
            TEST_FILTER "SegmentBitmapStore106cTest.*"
            PROPERTIES LABELS DLC-106c)
        gtest_discover_tests(falcon_download_tests
            TEST_FILTER "PullSourcePerEngine106bTest.*"
            PROPERTIES LABELS DLC-106b)
        gtest_discover_tests(falcon_download_tests
            TEST_FILTER "DownloadConfiguredFactory106aTest.*"
            PROPERTIES LABELS DLC-106a)
        gtest_discover_tests(falcon_download_tests
            TEST_FILTER "OutputFactory106d.*"
            PROPERTIES LABELS DLC-106d)
    endif()
endif()

# ============================================================================
# 子项目
# ============================================================================

# 核心库（拆分为四个独立包）
# 导出闭包重建标志的消费方重置：必须在 add_subdirectory 之前（子包 CMakeLists
# 在链接发生时 FORCE 置 ON，根目录在 configure_package_config_file 时读取）。
# 目录作用域的 imported target（子目录 find_package 创建的）根不可见，
# 存在性判定只能放在创建它的包 CMakeLists 里。
set(FALCON_PACKAGE_NEEDS_MINIUPNPC OFF CACHE INTERNAL "consumer needs miniupnpc" FORCE)
set(FALCON_PACKAGE_NEEDS_NATPMP OFF CACHE INTERNAL "consumer needs libnatpmp" FORCE)
set(FALCON_PACKAGE_NEEDS_LIBSSH2 OFF CACHE INTERNAL "consumer needs libssh2" FORCE)
set(FALCON_PACKAGE_NEEDS_LIBSMB2 OFF CACHE INTERNAL "consumer needs libsmb2" FORCE)
set(FALCON_PACKAGE_NEEDS_LIBTORRENT OFF CACHE INTERNAL "consumer needs libtorrent" FORCE)
set(FALCON_PACKAGE_NEEDS_SQLITE3 OFF CACHE INTERNAL "consumer needs sqlite3" FORCE)
add_subdirectory(libs/scheduler)
add_subdirectory(libs/connects)
add_subdirectory(libs/core)
if(FALCON_ENABLE_MEDIA)
    add_subdirectory(libs/media)
endif()
add_subdirectory(libs/protocols)
add_subdirectory(libs/download)
add_subdirectory(libs/storage)
add_subdirectory(libs/drives)
if(TARGET nlohmann_json::nlohmann_json AND (FALCON_BUILD_DAEMON OR FALCON_BUILD_DESKTOP))
    add_subdirectory(libs/task_files)
endif()
add_subdirectory(libs/common)
# 跨应用复用客户端（账号设备客户端 / swarm 客户端）：早于所有 apps/ 声明，
# 消费端显式链接与定义能力宏（ARCH-026）。
add_subdirectory(libs/clients)

# Drives SPI 插件：第三方依赖（curl/SQLite3/OpenSSL/json）只在这些独立
# MODULE 目标内链接；门面 libs/drives 保持零第三方依赖。
add_subdirectory(plugins/drives)

# 兼容性聚合 target
# 保留给历史用法，内部应用和测试应优先按需链接各子库，
# 以避免无关模块被隐式带入最终链接图。
add_library(falcon INTERFACE)
add_library(Falcon::falcon ALIAS falcon)
target_link_libraries(falcon
    INTERFACE
        falcon_core
        falcon_protocols
        falcon_storage
        falcon_drives
)

# Local crash handler (DIAG-001): separate process so the crashing process
# only needs to spawn it. It has no engine/Qt/account dependencies.
add_executable(falcon-crash-handler apps/crash_handler/main.cpp)
target_compile_features(falcon-crash-handler PRIVATE cxx_std_17)
if(WIN32)
    target_link_libraries(falcon-crash-handler PRIVATE dbghelp)
endif()
install(TARGETS falcon-crash-handler RUNTIME DESTINATION bin)

if(FALCON_BUILD_TESTS)
    add_executable(falcon_crash_probe apps/crash_handler/crash_probe.cpp)
    target_link_libraries(falcon_crash_probe PRIVATE falcon_core)
    target_compile_features(falcon_crash_probe PRIVATE cxx_std_17)

    # libs/core/tests is configured before these targets exist. Inject the
    # probe/handler paths here so the crash reporter integration test can
    # spawn the real binaries.
    if(TARGET falcon_core_tests)
        add_dependencies(falcon_core_tests falcon_crash_probe falcon-crash-handler)
        target_compile_definitions(falcon_core_tests PRIVATE
            FALCON_CRASH_PROBE_PATH="$<TARGET_FILE:falcon_crash_probe>"
            FALCON_CRASH_HANDLER_PATH="$<TARGET_FILE:falcon-crash-handler>"
        )
    endif()
endif()

# CLI 工具（可选）
if(FALCON_BUILD_CLI)
    add_subdirectory(apps/cli)
endif()

# Daemon 服务（可选）
if(FALCON_BUILD_DAEMON)
    add_subdirectory(apps/daemon)
endif()

# The desktop backend is a pure C++ adapter over Falcon core and daemon RPC.
# Build its contract tests without the Qt UI stack when desktop dependencies
# are unavailable (for example, headless builders without QtKeychain).
if(FALCON_BUILD_TESTS AND NOT FALCON_BUILD_DESKTOP AND
        TARGET falcon_daemon_rpc AND TARGET GTest::gtest)
    add_executable(falcon_desktop_backend_headless_tests
        apps/desktop/tests/download_backend_test.cpp
        apps/desktop/src/services/download_backend.cpp
    )
    target_include_directories(falcon_desktop_backend_headless_tests PRIVATE
        apps/desktop/src
        apps/daemon/src
        libs/protocols/tests/unit
        # DLC-104k: download_backend_test.cpp includes the test-only legacy
        # session harness, which lives outside the installed headers.
        libs/core/tests/support
    )
    target_link_libraries(falcon_desktop_backend_headless_tests PRIVATE
        Falcon::download
        falcon_daemon_rpc
        falcon_daemon_rpc_client
        Falcon::protocols
        Falcon::drives
        falcon_task_files
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
    )
    target_compile_features(falcon_desktop_backend_headless_tests PRIVATE cxx_std_17)
    include(GoogleTest)
    gtest_discover_tests(falcon_desktop_backend_headless_tests DISCOVERY_TIMEOUT 30)
endif()

# DLC-082：桌面进程内后端下载固定文件并验摘要的可执行烟测。与 Qt 桌面
# 开关解耦，只依赖桌面后端纯 C++ 适配器与 daemon RPC，可在 build-msvc
# 这类既有依赖前缀中直接构建，避免为新构建目录重复触发 vcpkg install。
if(FALCON_BUILD_TESTS AND TARGET falcon_daemon_rpc AND TARGET Falcon::protocols)
    add_executable(falcon_desktop_app_switch_consumer
        apps/desktop/tests/app_switch_consumer.cpp
        apps/desktop/src/services/download_backend.cpp
    )
    target_include_directories(falcon_desktop_app_switch_consumer PRIVATE
        apps/desktop/src
        apps/daemon/src
    )
    target_link_libraries(falcon_desktop_app_switch_consumer PRIVATE
        Falcon::download
        falcon_daemon_rpc
        falcon_daemon_rpc_client
        Falcon::protocols
        Falcon::drives
        falcon_task_files
        Threads::Threads
    )
    target_compile_features(falcon_desktop_app_switch_consumer PRIVATE cxx_std_17)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_test(NAME DLC106f.DesktopInProcessSdkDownload
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/desktop_inprocess_sdk_test.py"
                    "$<TARGET_FILE:falcon_desktop_app_switch_consumer>")
        set_tests_properties(DLC106f.DesktopInProcessSdkDownload PROPERTIES LABELS DLC-106f)
    endif()
endif()

if(Python3_Interpreter_FOUND AND TARGET falcon-cli AND TARGET falcon-daemon)
    add_test(NAME DLC106h.AppSwitchConsistency
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_app_switch.py"
                --cli "$<TARGET_FILE:falcon-cli>"
                --daemon "$<TARGET_FILE:falcon-daemon>"
                --desktop-consumer "$<TARGET_FILE:falcon_desktop_app_switch_consumer>"
                --work-dir "${CMAKE_CURRENT_BINARY_DIR}/dlc106h_app_switch")
    set_tests_properties(DLC106h.AppSwitchConsistency PROPERTIES LABELS DLC-106h RUN_SERIAL TRUE)
endif()

# Swarm 目录服务器（可选；依赖 daemon 包的 falcon_ws_protocol/falcon_daemon_core）
if(FALCON_BUILD_DAEMON AND FALCON_BUILD_SWARMD)
    add_subdirectory(apps/swarmd)
endif()

# The daemon's device verifier is independent of the Linux account service.
if(FALCON_BUILD_ACCOUNTD OR TARGET falcon-daemon)
    add_subdirectory(apps/accountd)
endif()

# Standalone market updater (PLUGIN-MARKET-001 slice 2): out-of-process
# fetch -> verify -> install, so the running app never loads fresh libraries.
if(FALCON_BUILD_MARKET_UPDATER)
    add_subdirectory(apps/market_updater)
endif()
find_package(Python3 COMPONENTS Interpreter QUIET)
if(FALCON_BUILD_TESTS AND Python3_EXECUTABLE AND TARGET falcon-market-updater)
    add_test(NAME PLUGCAT-003.UpdaterCliSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_catalog_release_install.py"
                --self-test)
    add_test(NAME PLUGCAT-003.UpdaterCliIntegration
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_catalog_release_install.py"
                --updater $<TARGET_FILE:falcon-market-updater>)
    set_tests_properties(PLUGCAT-003.UpdaterCliSelfTest
                         PLUGCAT-003.UpdaterCliIntegration
        PROPERTIES LABELS PLUGCAT-003)
endif()
if(Python3_Interpreter_FOUND)
    add_test(NAME ARCH026.ClientDependencyDirectionSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_shared_client_dependencies.py"
                --self-test)
    add_test(NAME ARCH026.ClientDependencyDirectionClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_shared_client_dependencies.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(ARCH026.ClientDependencyDirectionSelfTest
                         ARCH026.ClientDependencyDirectionClean
        PROPERTIES LABELS ARCH-026)
    add_test(NAME ARCH027.CmakeDependencyDirectionSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_cmake_dependency_direction.py"
                --self-test)
    add_test(NAME ARCH027.CmakeDependencyDirectionClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_cmake_dependency_direction.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(ARCH027.CmakeDependencyDirectionSelfTest
                         ARCH027.CmakeDependencyDirectionClean
        PROPERTIES LABELS ARCH-027)
    add_test(NAME UI-RD-003.NavigationParitySelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_ui_rd003_navigation_parity.py"
                --self-test)
    add_test(NAME UI-RD-003.NavigationParityClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_ui_rd003_navigation_parity.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(UI-RD-003.NavigationParitySelfTest
                         UI-RD-003.NavigationParityClean
        PROPERTIES LABELS UI-RD-003)
    add_test(NAME MOB-001.SdkBoundarySelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_minimal_consumer.py"
                --self-test)
    add_test(NAME MOB-001.SdkBoundaryClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_minimal_consumer.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(MOB-001.SdkBoundarySelfTest
                         MOB-001.SdkBoundaryClean
        PROPERTIES LABELS MOB-001)
    add_test(NAME SDK-012.OutOfTreeSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_out_of_tree_consumer.py"
                --self-test)
    add_test(NAME SDK-012.ConsumerPortabilityClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_out_of_tree_consumer.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(SDK-012.OutOfTreeSelfTest
                         SDK-012.ConsumerPortabilityClean
        PROPERTIES LABELS SDK-012)
    add_test(NAME SDK-003.TrimmingSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_build_trimming.py"
                --self-test)
    add_test(NAME SDK-003.BuildOptionGuardsClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_build_trimming.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(SDK-003.TrimmingSelfTest
                         SDK-003.BuildOptionGuardsClean
        PROPERTIES LABELS SDK-003)
    add_test(NAME SDK-009.PresetSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_sdk_build_manifest.py"
                --self-test)
    add_test(NAME SDK-009.PresetCombinationsClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/generate_sdk_build_manifest.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}" --check-presets)
    set_tests_properties(SDK-009.PresetSelfTest
                         SDK-009.PresetCombinationsClean
        PROPERTIES LABELS SDK-009)
    add_test(NAME MOB-010.ProtocolConfigsSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_mobile_protocol_configs.py"
                --self-test)
    add_test(NAME MOB-010.ProtocolConfigsPresetsClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_mobile_protocol_configs.py"
                --check-presets "${CMAKE_CURRENT_SOURCE_DIR}/CMakePresets.json")
    add_test(NAME MOB-010.ProtocolConfigsReportClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_mobile_protocol_configs.py"
                --check-report "${CMAKE_CURRENT_SOURCE_DIR}/docs/performance/mob010-protocol-configs.json")
    set_tests_properties(MOB-010.ProtocolConfigsSelfTest
                         MOB-010.ProtocolConfigsPresetsClean
                         MOB-010.ProtocolConfigsReportClean
        PROPERTIES LABELS MOB-010)
    add_test(NAME SDK-023.BenchmarkSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/benchmark_sdk_builds.py"
                --self-test)
    add_test(NAME SDK-023.BenchmarkReportClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/benchmark_sdk_builds.py"
                --check-report "${CMAKE_CURRENT_SOURCE_DIR}/docs/performance/sdk-build-benchmarks.json")
    set_tests_properties(SDK-023.BenchmarkSelfTest
                         SDK-023.BenchmarkReportClean
        PROPERTIES LABELS SDK-023)
    add_test(NAME SDK-024.PlatformMatrixSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_platform_matrix.py"
                --self-test)
    add_test(NAME SDK-024.PlatformMatrixClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_platform_matrix.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(SDK-024.PlatformMatrixSelfTest
                         SDK-024.PlatformMatrixClean
        PROPERTIES LABELS SDK-024)
    add_test(NAME PLUGCAT-001.CatalogSchemaSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/falcon_plugin_catalog.py"
                self-test)
    set_tests_properties(PLUGCAT-001.CatalogSchemaSelfTest
        PROPERTIES LABELS PLUGCAT-001)
    add_test(NAME PLUGCAT-004.TrustRootSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/falcon_catalog_trust.py"
                self-test)
    set_tests_properties(PLUGCAT-004.TrustRootSelfTest
        PROPERTIES LABELS PLUGCAT-004)
    add_test(NAME PLUGCAT-006.PublisherSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/falcon_plugin_publish.py"
                self-test)
    add_test(NAME PLUGCAT-006.PlatformMatrixClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/falcon_plugin_publish.py"
                check-matrix --matrix
                "${CMAKE_CURRENT_SOURCE_DIR}/docs/design/plugin-publish-platform-matrix.json")
    set_tests_properties(PLUGCAT-006.PublisherSelfTest
                         PLUGCAT-006.PlatformMatrixClean
        PROPERTIES LABELS PLUGCAT-006)
    add_test(NAME PLUGCAT-007.PublisherProtocolGateSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/falcon_plugin_publish.py"
                self-test --protocol-gate)
    set_tests_properties(PLUGCAT-007.PublisherProtocolGateSelfTest
        PROPERTIES LABELS PLUGCAT-007)
    add_test(NAME MED-024.ExampleSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_modes.py"
                self-test)
    add_test(NAME MED-024.ExampleReportClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_modes.py"
                check-report --report
                "${CMAKE_CURRENT_SOURCE_DIR}/docs/performance/media-mode-comparison.json")
    set_tests_properties(MED-024.ExampleSelfTest
                         MED-024.ExampleReportClean
        PROPERTIES LABELS MED-024)
    if(FALCON_ENABLE_MEDIA AND FALCON_BUILD_EXAMPLES)
        add_test(NAME MED-024.ExampleDemoRun
            COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_modes.py"
                    run-demo --demo $<TARGET_FILE:media_modes_demo>
                    --output "${CMAKE_CURRENT_BINARY_DIR}/media-mode-comparison.json"
                    --platform local --commit local)
        set_tests_properties(MED-024.ExampleDemoRun PROPERTIES LABELS MED-024)
    endif()
    add_test(NAME SDK-001.PublicHeaderSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_public_headers.py"
                --self-test)
    add_test(NAME SDK-001.PublicHeaderBoundaryClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_public_headers.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(SDK-001.PublicHeaderSelfTest
                         SDK-001.PublicHeaderBoundaryClean
        PROPERTIES LABELS SDK-001)
    add_test(NAME SDK-010.ApiCompatibilitySelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_api_compatibility.py"
                --self-test)
    add_test(NAME SDK-010.ApiBaselineClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_api_compatibility.py"
                --check-baseline "${CMAKE_CURRENT_SOURCE_DIR}"
                --baseline "${CMAKE_CURRENT_SOURCE_DIR}/docs/design/sdk-api-baseline.json")
    add_test(NAME SDK-010.LegacyExamplesCompile
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_api_compatibility.py"
                --compile-examples-from-source "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(SDK-010.ApiCompatibilitySelfTest
                         SDK-010.ApiBaselineClean
                         SDK-010.LegacyExamplesCompile
        PROPERTIES LABELS SDK-010)
    add_test(NAME MOB-006.CAbiSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_c_abi.py"
                --self-test)
    add_test(NAME MOB-006.CAbiStaticGuards
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_c_abi.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(MOB-006.CAbiSelfTest
                         MOB-006.CAbiStaticGuards
        PROPERTIES LABELS MOB-006)
    add_test(NAME SDK-022.ExamplesSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_language_examples.py"
                --self-test)
    add_test(NAME SDK-022.ExamplesPortabilityClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_language_examples.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(SDK-022.ExamplesSelfTest
                         SDK-022.ExamplesPortabilityClean
        PROPERTIES LABELS SDK-022)
    add_test(NAME MED-001.LayerSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_layer_boundaries.py"
                --self-test)
    add_test(NAME MED-001.LayerBoundaryClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_layer_boundaries.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}"
                --build-dir "${CMAKE_CURRENT_BINARY_DIR}")
    set_tests_properties(MED-001.LayerSelfTest
                         MED-001.LayerBoundaryClean
        PROPERTIES LABELS MED-001)
    add_test(NAME DEVACC-001.MirrorSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_devacc_mirrors.py"
                --self-test)
    add_test(NAME DEVACC-001.MirrorBaselineClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_devacc_mirrors.py"
                --check --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(DEVACC-001.MirrorSelfTest
                         DEVACC-001.MirrorBaselineClean
        PROPERTIES LABELS DEVACC-001)
    add_test(NAME UI-UX-010.ConsoleParitySelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_nas_console_parity.py"
                --self-test)
    add_test(NAME UI-UX-010.ConsoleParityClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_nas_console_parity.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(UI-UX-010.ConsoleParitySelfTest
                         UI-UX-010.ConsoleParityClean
        PROPERTIES LABELS UI-UX-010)
    add_test(NAME TODO-BLOCKERS.GuardSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_todo_blockers.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}" --self-test)
    add_test(NAME TODO-BLOCKERS.GuardClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_todo_blockers.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(TODO-BLOCKERS.GuardSelfTest
                         TODO-BLOCKERS.GuardClean
        PROPERTIES LABELS TODO-BLOCKERS)
    set(_english_comment_guard_files
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/CMakeLists.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/CMakeLists.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/resources/styles/fluent_dark.qss"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/resources/styles/fluent_light.qss"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/src/services/visual_spec_policy.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/src/services/visual_spec_policy.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/src/services/storage_service.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/autostart_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/cloud_page_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/device_pages_sharing_dialog_tests.inc"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/storage_service_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/theme_manager_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/visual_spec_audit_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/desktop/tests/visual_spec_policy_test.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/apps/daemon/src/rpc/json_rpc_server.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/protocols/plugins/webdav/webdav_plugin.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/protocols/tests/CMakeLists.txt"
        "${CMAKE_CURRENT_SOURCE_DIR}/libs/storage/plugins/kodo/kodo_browser.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_todo_blockers.py"
        "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_english_comments.py")
    add_test(NAME COMMENT-LANG.GuardSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_english_comments.py"
                --self-test --self-test-files ${_english_comment_guard_files})
    add_test(NAME COMMENT-LANG.GuardClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_english_comments.py"
                --files ${_english_comment_guard_files})
    set_tests_properties(COMMENT-LANG.GuardSelfTest
                         COMMENT-LANG.GuardClean
        PROPERTIES LABELS COMMENT-LANG)
    add_test(NAME MED-008.SwarmClientSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_swarm_client.py"
                --self-test)
    add_test(NAME MED-008.SwarmClientBoundaryClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_swarm_client.py"
                --check --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(MED-008.SwarmClientSelfTest
                         MED-008.SwarmClientBoundaryClean
        PROPERTIES LABELS MED-008)
    add_test(NAME MED-012.HttpRangeSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_swarm_client.py"
                --self-test)
    add_test(NAME MED-012.HttpRangeStaticGuard
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_media_swarm_client.py"
                --check --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    set_tests_properties(MED-012.HttpRangeSelfTest
                         MED-012.HttpRangeStaticGuard
        PROPERTIES LABELS MED-012)
    add_test(NAME SDK-006.DisabledModuleSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_disabled_modules.py"
                --self-test)
    add_test(NAME SDK-006.DisabledModuleStaticGuards
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_disabled_modules.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    if(TARGET falcon_core_tests)
        add_test(NAME SDK-006.DisabledModuleRuntimeProbe
            COMMAND ${CMAKE_COMMAND} -E env
                "FALCON_SDK006_REPORT=${CMAKE_CURRENT_BINARY_DIR}/sdk006-report.json"
                $<TARGET_FILE:falcon_core_tests>
                --gtest_filter=DisabledModuleIsolationTest.*)
        add_test(NAME SDK-006.DisabledModuleReportClean
            COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_disabled_modules.py"
                    --report "${CMAKE_CURRENT_BINARY_DIR}/sdk006-report.json")
        set_tests_properties(SDK-006.DisabledModuleRuntimeProbe
                             SDK-006.DisabledModuleReportClean
            PROPERTIES LABELS SDK-006)
        set_tests_properties(SDK-006.DisabledModuleReportClean
            PROPERTIES DEPENDS SDK-006.DisabledModuleRuntimeProbe)
    endif()
    set_tests_properties(SDK-006.DisabledModuleSelfTest
                         SDK-006.DisabledModuleStaticGuards
        PROPERTIES LABELS SDK-006)
endif()

# daemon / CLI 对账号与 swarm 客户端的依赖已移至各自 CMakeLists 显式声明
# （ARCH-026）；此处仅保留 e2e 测试装配（需要 falcon-swarmd 二进制路径）。

# daemon swarm e2e 接线（§16.6 真二进制验收）：falcon-swarmd + 两个
# falcon-daemon 回环。与 FALCON_HAS_SWARM 同款事后补链形态——daemon tests
# 子目录先于 swarmd 处理，target 注册时链接与宏尚不可用。缺任一 target
# （无 CURL / swarmd 未构建 / 测试关闭）时 e2e 保持 disabled 模式（单 skip 占位）
if(TARGET falcon_daemon_swarm_e2e_tests AND TARGET falcon_swarm_client
        AND TARGET falcon-swarmd AND TARGET falcon-daemon)
    target_link_libraries(falcon_daemon_swarm_e2e_tests PRIVATE falcon_swarm_client)
    target_compile_definitions(falcon_daemon_swarm_e2e_tests PRIVATE
        FALCON_SWARMD_BIN="$<TARGET_FILE:falcon-swarmd>"
        FALCON_DAEMON_BIN="$<TARGET_FILE:falcon-daemon>"
        FALCON_SWARM_E2E_ENABLED=1)
endif()

# Desktop 应用（可选）
if(FALCON_BUILD_DESKTOP)
    add_subdirectory(apps/desktop)
endif()

# 示例代码（可选）
if(FALCON_BUILD_EXAMPLES)
    enable_language(C)
    add_subdirectory(examples)
    if(TARGET protocol_provider_host_verify)
        add_test(NAME PLUGCAT-007.MinimalProviderSelfTest
            COMMAND $<TARGET_FILE:protocol_provider_host_verify>
                    $<TARGET_FILE:protocol_provider_minimal>)
        set_tests_properties(PLUGCAT-007.MinimalProviderSelfTest
            PROPERTIES LABELS PLUGCAT-007)
    endif()
    if(TARGET resource_browser_provider_host_verify)
        add_test(NAME PLUGCAT-008.MinimalProviderSelfTest
            COMMAND $<TARGET_FILE:resource_browser_provider_host_verify>
                    $<TARGET_FILE:resource_browser_provider_minimal>)
        set_tests_properties(PLUGCAT-008.MinimalProviderSelfTest
            PROPERTIES LABELS PLUGCAT-008)
    endif()
    add_test(NAME PLUGCAT-008.PublisherStorageGateSelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/falcon_plugin_publish.py"
                self-test --storage-gate)
    set_tests_properties(PLUGCAT-008.PublisherStorageGateSelfTest
        PROPERTIES LABELS PLUGCAT-008)
    if(Python3_Interpreter_FOUND)
        add_test(NAME MOB-006.CAbiRuntime
            COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_c_abi.py"
                    --run-example $<TARGET_FILE:sdk_c_abi_example>
                    --work-dir "${CMAKE_CURRENT_BINARY_DIR}/mob006-runtime")
        set_tests_properties(MOB-006.CAbiRuntime PROPERTIES LABELS MOB-006)
    endif()
    if(Python3_Interpreter_FOUND)
        add_test(NAME SDK-022.ExamplesRuntime
            COMMAND ${Python3_EXECUTABLE}
                    "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_sdk_language_examples.py"
                    --run-build "${CMAKE_CURRENT_BINARY_DIR}"
                    --work-dir "${CMAKE_CURRENT_BINARY_DIR}/sdk022-runtime")
        set_tests_properties(SDK-022.ExamplesRuntime PROPERTIES LABELS SDK-022)
    endif()
endif()

# ============================================================================
# 安装配置
# ============================================================================

include(GNUInstallDirs)

# 导出目标配置
# Collect internal plugin targets for export
set(FALCON_PLUGIN_EXPORT_TARGETS)
if(TARGET falcon_plugin_ftp)
    list(APPEND FALCON_PLUGIN_EXPORT_TARGETS falcon_plugin_ftp)
    install(TARGETS falcon_plugin_ftp EXPORT FalconTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
endif()
if(TARGET falcon_plugin_bittorrent)
    list(APPEND FALCON_PLUGIN_EXPORT_TARGETS falcon_plugin_bittorrent)
    install(TARGETS falcon_plugin_bittorrent EXPORT FalconTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
endif()
if(TARGET falcon_plugin_sftp)
    list(APPEND FALCON_PLUGIN_EXPORT_TARGETS falcon_plugin_sftp)
    install(TARGETS falcon_plugin_sftp EXPORT FalconTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
endif()
if(TARGET falcon_plugin_webdav)
    list(APPEND FALCON_PLUGIN_EXPORT_TARGETS falcon_plugin_webdav)
    install(TARGETS falcon_plugin_webdav EXPORT FalconTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    )
endif()

install(EXPORT FalconTargets
    FILE FalconTargets.cmake
    NAMESPACE Falcon::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Falcon
)

# 生成配置文件
include(CMakePackageConfigHelpers)

set(FALCON_PACKAGE_NEEDS_SPDLOG OFF)
if(spdlog_FOUND)
    set(FALCON_PACKAGE_NEEDS_SPDLOG ON)
endif()

set(FALCON_PACKAGE_NEEDS_NLOHMANN_JSON OFF)
if(nlohmann_json_FOUND)
    set(FALCON_PACKAGE_NEEDS_NLOHMANN_JSON ON)
endif()

set(FALCON_PACKAGE_NEEDS_CURL OFF)
if(CURL_FOUND AND (
    FALCON_ENABLE_HTTP OR
    FALCON_ENABLE_FTP OR
    FALCON_ENABLE_WEBDAV OR
    FALCON_ENABLE_RESOURCE_BROWSER OR
    FALCON_ENABLE_CLOUD_STORAGE OR
    FALCON_ENABLE_RESOURCE_SEARCH OR
    FALCON_ENABLE_MEDIA
))
    set(FALCON_PACKAGE_NEEDS_CURL ON)
endif()

set(FALCON_PACKAGE_NEEDS_OPENSSL OFF)
if(OpenSSL_FOUND)
    set(FALCON_PACKAGE_NEEDS_OPENSSL ON)
elseif(OPENSSL_FOUND)
    set(FALCON_PACKAGE_NEEDS_OPENSSL ON)
endif()

# sqlite3 标志由 libfalcon-drives 在链接点打标（其 find_package 的结果
# 目录作用域内，根目录 SQLite3_FOUND 不可见），见 drives CMakeLists

# vendored libmetalink 的 PRIVATE 静态依赖 expat：libmetalink 是普通（非
# imported）目标，根目录可见，可在此判定
set(FALCON_PACKAGE_NEEDS_EXPAT OFF)
if(TARGET libmetalink)
    set(FALCON_PACKAGE_NEEDS_EXPAT ON)
endif()

configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/cmake/FalconConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Falcon
)

write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)

install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/Falcon
)

# ============================================================================
# 项目总结
# ============================================================================

message(STATUS "========================================")
message(STATUS "Falcon Downloader - Configuration Summary")
message(STATUS "========================================")
message(STATUS "Version: ${PROJECT_VERSION}")
message(STATUS "Build Type: ${CMAKE_BUILD_TYPE}")
message(STATUS "C++ Standard: ${CMAKE_CXX_STANDARD}")
message(STATUS "")
message(STATUS "Build Options:")
message(STATUS "  Build Tests: ${FALCON_BUILD_TESTS}")
message(STATUS "  Build Examples: ${FALCON_BUILD_EXAMPLES}")
message(STATUS "  Build CLI: ${FALCON_BUILD_CLI}")
message(STATUS "  Build Daemon: ${FALCON_BUILD_DAEMON}")
message(STATUS "  Build Swarmd: ${FALCON_BUILD_SWARMD}")
message(STATUS "  Build Desktop: ${FALCON_BUILD_DESKTOP}")
message(STATUS "")
message(STATUS "Plugin Options:")
message(STATUS "  HTTP/HTTPS: ${FALCON_ENABLE_HTTP}")
message(STATUS "  FTP: ${FALCON_ENABLE_FTP}")
message(STATUS "  BitTorrent: ${FALCON_ENABLE_BITTORRENT}")
message(STATUS "  SFTP: ${FALCON_ENABLE_SFTP}")
message(STATUS "  WebDAV: ${FALCON_ENABLE_WEBDAV}")
message(STATUS "  Metalink: ${FALCON_ENABLE_METALINK}")
message(STATUS "")
message(STATUS "Install Prefix: ${CMAKE_INSTALL_PREFIX}")
message(STATUS "========================================")
