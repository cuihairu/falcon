cmake_minimum_required(VERSION 3.15)

project(libfalcon-core
    VERSION 0.1.0
    DESCRIPTION "Falcon core download engine library"
    LANGUAGES CXX
)

# MSVC：源码/执行字符集统一 UTF-8。全库注释与字符串字面量携带 UTF-8
# 中文，无 BOM 时 MSVC 按 locale 代码页解码（zh-CN CP936 双字节配对
# 可吞换行/引号 → C4819/C2001 类红面），/utf-8 消除 locale 依赖。
# 独立 configure（vcpkg 端口形态）不经根 CMakeLists，必须自带
if(MSVC)
    add_compile_options(/utf-8)
endif()

# ============================================================================
# Shared-build wiring（BUILD_SHARED_LIBS=ON，vcpkg 动态 triplet 形态）
#
# PIC 开关只挂共享构建——静态构建整块跳过（零行为变化）。共享形态下
# 库对象必须位置无关；静态构建保持既有非 PIC 编译面不变
# ============================================================================
if(BUILD_SHARED_LIBS)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# ============================================================================
# Dependencies
# ============================================================================

find_package(Threads REQUIRED)
find_package(spdlog QUIET)
find_package(nlohmann_json QUIET)
find_package(OpenSSL QUIET)

if(NOT TARGET Falcon::scheduler)
    find_package(FalconScheduler CONFIG REQUIRED)
endif()

# ============================================================================
# Core library
# ============================================================================

add_library(falcon_core
    src/download_engine.cpp
    src/instance_config.cpp
    src/capability_query.cpp
    src/execution_backend.cpp
    src/external_task_link.cpp
    src/download_target.cpp
    src/host_task_store.cpp
    src/app_lifecycle_policy.cpp
    src/resource_policy.cpp
    src/sdk_app_registry.cpp
    src/signed_grant.cpp
    src/tenant_scoped_index.cpp
    src/device_authorization.cpp
    src/content_authorization.cpp
    src/revocation_degradation.cpp
    src/trust_profile.cpp
    src/tenant_quota_ledger.cpp
    src/provider_isolation.cpp
    src/developer_console.cpp
    src/sdk_contract_suite.cpp
    src/session_roles.cpp
    src/bandwidth_budget.cpp
    src/data_flow_budget.cpp
    src/logger.cpp
    src/download_task.cpp
    src/output_reservation.cpp
    src/output_committer.cpp
    src/pending_write_budget.cpp
    src/download_output.cpp
    src/positioned_output.cpp
    src/segment_store.cpp
    src/task_control_service.cpp
    src/task_manager.cpp
    src/task_manager_event_bridge.cpp
    src/task_manager_listener_registry.cpp
    src/thread_pool.cpp
    src/protocol_registry.cpp
    src/event_dispatcher.cpp
    src/password_manager.cpp
    src/thread_watchdog.cpp
    src/crash_reporter.cpp
    src/version.cpp
)

add_library(Falcon::core ALIAS falcon_core)

# 导出名与文档/别名一致（Falcon::core）——默认导出名为真实 target 名
# （Falcon::falcon_core），外部消费方按别名找不到目标
set_target_properties(falcon_core PROPERTIES EXPORT_NAME core)

target_include_directories(falcon_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
        ${CMAKE_CURRENT_SOURCE_DIR}
)

target_compile_features(falcon_core PUBLIC cxx_std_17)
if(MSVC)
    # Public headers contain UTF-8 comments; consumers must parse them with
    # the same source/execution encoding as this target.
    target_compile_options(falcon_core PUBLIC /utf-8)
endif()

if(BUILD_SHARED_LIBS)
    # MSVC 共享库导出接线：FALCON_EXPORTS/FALCON_IMPORTS 宏全库零消费
    # （无任何 __declspec 接线），共享构建导出表为空 = 坏 DLL。CMake 在
    # MSVC 构建期枚举符号生成 .def 自动导出（非 MSVC 平台忽略此属性）
    set_target_properties(falcon_core PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
    # SONAME 主版本号：装载期据此拒绝不兼容的共享库（与 C ABI 的 major
    # 校验一致）。静态库构建不设置这些属性。
    set_target_properties(falcon_core PROPERTIES
        VERSION ${PROJECT_VERSION}
        SOVERSION ${PROJECT_VERSION_MAJOR}
    )
endif()

target_link_libraries(falcon_core
    PUBLIC
        Threads::Threads
    PRIVATE
        Falcon::scheduler
)

if(WIN32)
    target_link_libraries(falcon_core PUBLIC ws2_32)
    # DIAG-003: StackWalk64/SymFromAddr need dbghelp for Windows stack samples.
    target_link_libraries(falcon_core PRIVATE dbghelp)
endif()

if(nlohmann_json_FOUND AND TARGET nlohmann_json::nlohmann_json)
    target_link_libraries(falcon_core PRIVATE nlohmann_json::nlohmann_json)
    target_compile_definitions(falcon_core PRIVATE FALCON_USE_NLOHMANN_JSON)
endif()

if(spdlog_FOUND)
    target_link_libraries(falcon_core PUBLIC spdlog::spdlog)
    target_compile_definitions(falcon_core PUBLIC FALCON_USE_SPDLOG)
endif()

if(OPENSSL_FOUND AND TARGET OpenSSL::Crypto AND TARGET OpenSSL::SSL)
    target_link_libraries(falcon_core PUBLIC OpenSSL::Crypto OpenSSL::SSL)
    target_compile_definitions(falcon_core PRIVATE FALCON_USE_OPENSSL)
elseif(OPENSSL_FOUND)
    message(WARNING "OpenSSL found without imported CMake targets; OpenSSL-dependent features will remain disabled")
endif()

# ============================================================================
# Installation rules
# ============================================================================

include(GNUInstallDirs)

# 独立 configure（vcpkg 端口形态，本包为顶层 project）时根目录的
# FalconTargets 导出集无人 install——本包自带 FalconCoreTargets 导出与
# FalconCoreConfig；monorepo 树内沿用 FalconTargets（#12 验收过的单体
# find_package(Falcon) 消费路径零变化）。判定锚 = 顶层 configure（core
# 无上游包，TARGET 锚不适用于本包）
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(FALCON_CORE_EXPORT_SET FalconCoreTargets)
else()
    set(FALCON_CORE_EXPORT_SET FalconTargets)
endif()

install(TARGETS falcon_core
    EXPORT ${FALCON_CORE_EXPORT_SET}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY include/falcon
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp" PATTERN "*.h"
)

# MOB-005: optional SQLite backend for daemon-independent host persistence.
# Disabled by default so SDK-lite and minimal mobile builds never pull SQLite.
option(FALCON_ENABLE_HOST_SQLITE "Build optional SQLite host task store (MOB-005)" OFF)
if(FALCON_ENABLE_HOST_SQLITE)
    find_package(SQLite3 REQUIRED)
    if(TARGET SQLite::SQLite3 OR TARGET SQLite3::SQLite3)
        add_library(falcon_host_sqlite_store STATIC src/sqlite_host_task_store.cpp)
        add_library(Falcon::host_sqlite_store ALIAS falcon_host_sqlite_store)
        set_target_properties(falcon_host_sqlite_store PROPERTIES EXPORT_NAME host_sqlite_store)
        target_compile_features(falcon_host_sqlite_store PUBLIC cxx_std_17)
        target_include_directories(falcon_host_sqlite_store PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
        )
        target_link_libraries(falcon_host_sqlite_store PUBLIC falcon_core)
        if(TARGET SQLite::SQLite3)
            target_link_libraries(falcon_host_sqlite_store PUBLIC SQLite::SQLite3)
        else()
            target_link_libraries(falcon_host_sqlite_store PUBLIC SQLite3::SQLite3)
        endif()
        install(TARGETS falcon_host_sqlite_store EXPORT ${FALCON_CORE_EXPORT_SET}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
        )
    else()
        message(WARNING "FALCON_ENABLE_HOST_SQLITE=ON but no SQLite3 imported target found")
    endif()
endif()

# 独立形态专属：每包 Config（monorepo 树内根目录负责 FalconConfig）
if(FALCON_CORE_EXPORT_SET STREQUAL "FalconCoreTargets")
    # 消费侧闭包打标：与上方链接点同条件（target 存在性，非 FOUND 布尔
    # ——构建侧要求 targets 齐备才链接，导出闭包只在链接时才引用它们）
    set(FALCON_CORE_PACKAGE_NEEDS_SPDLOG OFF)
    if(TARGET spdlog::spdlog)
        set(FALCON_CORE_PACKAGE_NEEDS_SPDLOG ON)
    endif()
    set(FALCON_CORE_PACKAGE_NEEDS_OPENSSL OFF)
    if(TARGET OpenSSL::Crypto AND TARGET OpenSSL::SSL)
        set(FALCON_CORE_PACKAGE_NEEDS_OPENSSL ON)
    endif()

    include(CMakePackageConfigHelpers)
    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/FalconCoreConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/FalconCoreConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconCore
    )
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/FalconCoreConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(EXPORT FalconCoreTargets
        FILE FalconCoreTargets.cmake
        NAMESPACE Falcon::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconCore
    )
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/FalconCoreConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/FalconCoreConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconCore
    )
endif()

# ============================================================================
# Tests
# ============================================================================

if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)

    if(FALCON_ENABLE_COVERAGE)
        include(cmake/CodeCoverage.cmake OPTIONAL)
        if(COMMAND setup_coverage_target)
            setup_coverage_target(falcon_coverage
                "*/libfalcon-core/tests/*"
                "*/build-*/*"
            )
        endif()
    endif()
endif()
