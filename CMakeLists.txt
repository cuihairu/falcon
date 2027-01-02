cmake_minimum_required(VERSION 3.15)

include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/FalconVersion.cmake)

project(Falcon
    VERSION ${FALCON_PROJECT_VERSION}
    DESCRIPTION "Modern multi-protocol downloader library and tools"
    LANGUAGES CXX
)

# Windows resource compilation (falcon-desktop app.rc: icon + VERSIONINFO).
# Without RC enabled, .rc sources are silently ignored and the nightly exe PE
# has no resource section (neither icon nor version info embedded).
if(WIN32)
    enable_language(RC)
endif()

# ============================================================================
# Global settings
# ============================================================================

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Enable folder organization in IDEs
set_property(GLOBAL PROPERTY USE_FOLDERS ON)

# ============================================================================
# User-configurable options
# ============================================================================

# Build options
option(FALCON_BUILD_TESTS "Build tests" ON)
option(FALCON_BUILD_EXAMPLES "Build examples" ON)
option(FALCON_BUILD_CLI "Build CLI tool" ON)
option(FALCON_BUILD_DAEMON "Build daemon service" ON)
option(FALCON_BUILD_MARKET_UPDATER "Build standalone market updater" ON)
# Swarm rendezvous service (P2SP network, docs/developer/p2sp-network.md section 12 phase 0).
# Requires FALCON_BUILD_DAEMON=ON (reuses falcon_ws_protocol and falcon_daemon_core
# from the daemon package); gracefully skipped when nlohmann_json or OpenSSL is missing.
option(FALCON_BUILD_SWARMD "Build swarm rendezvous service (falcon-swarmd)" ON)
option(FALCON_BUILD_ACCOUNTD "Build Linux account service (falcon-accountd)" OFF)
if(FALCON_BUILD_ACCOUNTD AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    message(STATUS "Skipping Linux-only falcon-accountd on ${CMAKE_SYSTEM_NAME}")
    set(FALCON_BUILD_ACCOUNTD OFF)
endif()
option(FALCON_BUILD_DESKTOP "Build desktop GUI application" ON)

# Plugin switches
option(FALCON_ENABLE_HTTP "Enable HTTP/HTTPS plugin" ON)
option(FALCON_ENABLE_FTP "Enable FTP plugin" ON)
option(FALCON_ENABLE_BITTORRENT "Enable BitTorrent plugin" ON)
option(FALCON_ENABLE_SFTP "Enable SFTP plugin" ON)
option(FALCON_ENABLE_WEBDAV "Enable WebDAV plugin" ON)
option(FALCON_ENABLE_METALINK "Enable Metalink plugin" ON)

# Proprietary protocol plugins
# Legacy wrapper protocols stay enabled (todo LINK-001/005/006): thunder://,
# qqdl/flashget links share the desktop/CLI/daemon task entry point, so they
# are part of the default build; new wrapper protocols remain optional.
option(FALCON_ENABLE_THUNDER "Enable Thunder protocol plugin" ON)
option(FALCON_ENABLE_QQDL "Enable QQDL protocol plugin" ON)
option(FALCON_ENABLE_FLASHGET "Enable FlashGet protocol plugin" ON)
option(FALCON_ENABLE_ED2K "Enable ED2K protocol plugin" OFF)
option(FALCON_ENABLE_HLS "Enable HLS/DASH protocol plugin" OFF)
# MED-001: optional standalone five-layer media contract library; OFF by
# default so the base package has no media objects or dependencies
option(FALCON_ENABLE_MEDIA "Enable layered media streaming contract (MED-001)" OFF)
# interconnect sources any more (identity/pairing/NAT/groups/permissions moved
# to Falcon::connects); the switch now only gates the legacy protocol sources
# and the acceptance drivers that exercise them.


# Storage/Drives feature switches
option(FALCON_ENABLE_RESOURCE_BROWSER "Enable resource browser functionality" ON)
# Per-provider browser switches (vcpkg feature mapping, see
# docs/developer/packaging.md section 5.2); take effect only when
# RESOURCE_BROWSER is ON, default ON preserves current behavior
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

# Dependency management
option(FALCON_USE_SYSTEM_LIBS "Use system libraries instead of vcpkg" OFF)
option(FALCON_USE_STATIC_LIBS "Link dependencies statically" OFF)

# Development options
option(FALCON_ENABLE_COVERAGE "Enable code coverage" OFF)
option(FALCON_ENABLE_SANITIZERS "Enable sanitizers (ASan, UBSan)" OFF)
# Failure injection points (falcon::detail::inject_failure): enabled automatically
# for test builds; production builds (FALCON_BUILD_TESTS=OFF) compile to constant
# false and are fully optimized away.
option(FALCON_ENABLE_FAILURE_INJECTION "Enable failure injection points" OFF)

# Global compile definitions must be set before add_subdirectory so all packages
# agree (the macro affects inline definitions in injection.hpp across TUs).
if(FALCON_ENABLE_FAILURE_INJECTION OR FALCON_BUILD_TESTS)
    add_compile_definitions(FALCON_FAILURE_INJECTION=1)
endif()

# ============================================================================
# Compiler warnings and language standard
# ============================================================================

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(
        -Wall -Wextra -Wpedantic
        -Wcast-align
        -Wunused
        -Wconversion
        -Wsign-conversion
        -Wformat=2
        # C++-only switches are gated by language: vendored C libraries
        # (third_party/libmetalink) warn "valid for C++/ObjC++ but not for C".
        $<$<COMPILE_LANGUAGE:CXX>:-Wnon-virtual-dtor>
        $<$<COMPILE_LANGUAGE:CXX>:-Woverloaded-virtual>
    )

    # Code coverage support (GCC/Clang)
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
        # Unify source/execution charset to UTF-8 (matching GCC/Clang defaults).
        # UTF-8 sources without BOM decoded by MSVC locale code page (CP936)
        # can swallow newlines/quotes and trigger C4819/C2001 errors.
        /utf-8
    )

    # MSVC has no native code coverage; external tools like OpenCppCoverage are needed
    if(FALCON_ENABLE_COVERAGE)
        message(WARNING "Code coverage on MSVC requires external tools like OpenCppCoverage")
    endif()
endif()

# ============================================================================
# Dependency lookup
# ============================================================================

include(cmake/Dependencies.cmake)

# ============================================================================
# Tests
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

        # DLC-070: standalone connects entry-point lifecycle regression.
        add_executable(falconnects_tests libs/connects/tests/connects_test.cpp)
        target_link_libraries(falconnects_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_tests PROPERTIES LABELS DLC-070)

        # DLC-071: device identity and catalog (internal module tests use PRIVATE include path).
        add_executable(falconnects_identity_tests libs/connects/tests/identity_test.cpp)
        target_include_directories(falconnects_identity_tests PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/libs/connects/src)
        target_link_libraries(falconnects_identity_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_identity_tests PROPERTIES LABELS DLC-071)

        # DLC-072: device discovery and candidate endpoint management.
        add_executable(falconnects_discovery_tests libs/connects/tests/discovery_test.cpp)
        target_link_libraries(falconnects_discovery_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_discovery_tests PROPERTIES LABELS DLC-072)

        # DLC-073: accountless pairing and trust establishment.
        add_executable(falconnects_pairing_tests libs/connects/tests/pairing_test.cpp)
        target_link_libraries(falconnects_pairing_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_pairing_tests PROPERTIES LABELS DLC-073)

        add_executable(falconnects_pairing_types_tests libs/connects/tests/pairing_types_test.cpp)
        target_link_libraries(falconnects_pairing_types_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_pairing_types_tests PROPERTIES LABELS DLC-073)

        # DLC-074: device channel and direct connection loopback.
        add_executable(falconnects_channel_tests libs/connects/tests/channel_test.cpp)
        target_link_libraries(falconnects_channel_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_channel_tests PROPERTIES LABELS DLC-074)

        # DLC-075: NAT probing and relay fallback.
        add_executable(falconnects_nat_tests libs/connects/tests/nat_test.cpp)
        target_link_libraries(falconnects_nat_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_nat_tests PROPERTIES LABELS DLC-075)

        # DLC-076: group membership and revocation propagation.
        add_executable(falconnects_group_tests libs/connects/tests/group_test.cpp)
        target_link_libraries(falconnects_group_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_group_tests PROPERTIES LABELS DLC-076)

        # DLC-077: capability authorization and permission sync.
        add_executable(falconnects_permission_tests libs/connects/tests/permission_test.cpp)
        target_link_libraries(falconnects_permission_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_permission_tests PROPERTIES LABELS DLC-077)

        # DLC-090: authorized single-range delegation fetch.
        add_executable(falconnects_delegation_tests libs/connects/tests/delegation_test.cpp)
        target_link_libraries(falconnects_delegation_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_delegation_tests PROPERTIES LABELS DLC-090)

        # DLC-091: delegation lease expiry and renewal.
        add_executable(falconnects_delegation_renewal_tests libs/connects/tests/delegation_renewal_test.cpp)
        target_link_libraries(falconnects_delegation_renewal_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_delegation_renewal_tests PROPERTIES LABELS DLC-091)

        # DLC-092: delegation result deduplication.
        add_executable(falconnects_fetch_result_tests libs/connects/tests/fetch_result_test.cpp)
        target_link_libraries(falconnects_fetch_result_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_fetch_result_tests PROPERTIES LABELS DLC-092)

        # DLC-093: lease invalidation after crash and unpersisted range redispatch.
        add_executable(falconnects_fetch_recovery_tests libs/connects/tests/fetch_recovery_test.cpp)
        target_link_libraries(falconnects_fetch_recovery_tests PRIVATE Falcon::connects GTest::gtest_main)
        gtest_discover_tests(falconnects_fetch_recovery_tests PROPERTIES LABELS DLC-093)

        # DLC-094: collaboration benefit and degradation evaluation (timing model is opt-in).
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
# Subprojects
# ============================================================================

# Core library (split into four independent packages)
# Reset the exported-closure rebuild flag for consumers before add_subdirectory
# (subpackage CMakeLists FORCE it ON at link time; root reads it in configure_package_config_file).
# Directory-scoped imported targets created by find_package in subdirectories
# are invisible at root; existence checks belong in the creating package.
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
# Cross-app shared clients (account/device client and swarm client): declared before all apps/,
# consumers link explicitly and define capability macros (ARCH-026).
add_subdirectory(libs/clients)

# Drives SPI plugins: third-party dependencies (curl/SQLite3/OpenSSL/json) are linked
# only inside these MODULE targets; the facade libs/drives stays free of third-party deps.
add_subdirectory(plugins/drives)

# Compatibility aggregate target
# Kept for legacy usage; internal apps and tests should link required sublibraries directly
# to avoid pulling unrelated modules into the final link graph.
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

# CLI tool (optional)
if(FALCON_BUILD_CLI)
    add_subdirectory(apps/cli)
endif()

# Daemon service (optional)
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

# DLC-082: executable smoke test for in-process desktop backend downloading a fixed file
# and checking its digest. Decoupled from the Qt desktop switch; depends only on the pure C++
# backend adapter and daemon RPC, so it builds in existing prefixes like build-msvc without re-running vcpkg install.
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
    # SDK-002: the three-entry (CLI / daemon / desktop consumer) same-case run.
    set_tests_properties(DLC106h.AppSwitchConsistency PROPERTIES LABELS "DLC-106h;SDK-002" RUN_SERIAL TRUE)
endif()

# Swarm rendezvous service (optional; requires falcon_ws_protocol/falcon_daemon_core from daemon package)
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
    add_test(NAME CORE-COVERAGE.SelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_core_coverage.py"
                --self-test)
    set_tests_properties(CORE-COVERAGE.SelfTest
        PROPERTIES LABELS CORE-COVERAGE)
    add_test(NAME CODECOV-TARGETS.SelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_codecov_targets.py"
                --self-test)
    add_test(NAME CODECOV-TARGETS.ConfigClean
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/verify_codecov_targets.py"
                --repo "${CMAKE_CURRENT_SOURCE_DIR}")
    add_test(NAME CODECOV-STATUS.SelfTest
        COMMAND ${Python3_EXECUTABLE}
                "${CMAKE_CURRENT_SOURCE_DIR}/scripts/check_codecov_status.py"
                --self-test)
    set_tests_properties(CODECOV-TARGETS.SelfTest CODECOV-TARGETS.ConfigClean
                         CODECOV-STATUS.SelfTest
        PROPERTIES LABELS CODECOV-TARGETS)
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

# daemon/CLI dependencies on account and swarm clients moved to their own CMakeLists (ARCH-026);
# only e2e test wiring remains here (requires the falcon-swarmd binary path).

# daemon swarm e2e wiring (section 16.6 real-binary acceptance): falcon-swarmd + two
# falcon-daemon loopback. Same post-hoc link pattern as FALCON_HAS_SWARM: daemon tests
# are processed before swarmd, so links and macros are unavailable at target registration. If any target
# is missing (no CURL / swarmd not built / tests off), e2e stays disabled (single skip placeholder).
if(TARGET falcon_daemon_swarm_e2e_tests AND TARGET falcon_swarm_client
        AND TARGET falcon-swarmd AND TARGET falcon-daemon)
    target_link_libraries(falcon_daemon_swarm_e2e_tests PRIVATE falcon_swarm_client)
    target_compile_definitions(falcon_daemon_swarm_e2e_tests PRIVATE
        FALCON_SWARMD_BIN="$<TARGET_FILE:falcon-swarmd>"
        FALCON_DAEMON_BIN="$<TARGET_FILE:falcon-daemon>"
        FALCON_SWARM_E2E_ENABLED=1)
endif()

# Desktop application (optional)
if(FALCON_BUILD_DESKTOP)
    add_subdirectory(apps/desktop)
endif()

# Example code (optional)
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
# Installation configuration
# ============================================================================

include(GNUInstallDirs)

# Exported target configuration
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

# Generate configuration files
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

# sqlite3 flags are tagged by libfalcon-drives at the link point (its find_package results
# are directory-scoped, so root SQLite3_FOUND is invisible); see drives CMakeLists

# vendored libmetalink's PRIVATE static dependency expat: libmetalink is a normal (non-imported)
# target visible at root, so it can be checked here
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
# Project summary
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
