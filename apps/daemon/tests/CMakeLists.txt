# Falcon Daemon Tests
cmake_minimum_required(VERSION 3.15)

project(falcon_daemon_tests
    VERSION 0.1.0
    DESCRIPTION "Falcon daemon tests"
    LANGUAGES CXX
)

find_package(GTest QUIET)
if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping falcon-daemon tests")
    return()
endif()

enable_testing()

add_executable(falcon_daemon_application_tests
    daemon_application_test.cpp
)
target_link_libraries(falcon_daemon_application_tests
    PRIVATE
        falcon_daemon_application
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)
target_include_directories(falcon_daemon_application_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_compile_features(falcon_daemon_application_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_daemon_application_tests)

# RPC Tests（含 WebSocket 事件流订阅 + MCP 端点 + MCP stdio 薄壳）
add_executable(falcon_daemon_rpc_tests
    json_rpc_server_test.cpp
    websocket_test.cpp
    mcp_server_test.cpp
    mcp_server_test_part2.cpp
)

# MCP stdio 薄壳（桥层 fake 单测 + 真 curl 回环 e2e）：
# 薄壳库仅在 CURL 可用时存在
if(TARGET falcon_daemon_mcp_stdio)
    target_sources(falcon_daemon_rpc_tests PRIVATE mcp_stdio_test.cpp)
    target_link_libraries(falcon_daemon_rpc_tests PRIVATE falcon_daemon_mcp_stdio)
endif()

target_link_libraries(falcon_daemon_rpc_tests
    PRIVATE
        falcon_daemon_rpc
        GTest::gtest
        GTest::gtest_main
)

target_include_directories(falcon_daemon_rpc_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_rpc_tests PRIVATE cxx_std_17)
target_compile_definitions(falcon_daemon_rpc_tests PRIVATE
    $<$<BOOL:${FALCON_PACKAGE_NEEDS_LIBSSH2}>:FALCON_TEST_SFTP_BROWSER>
    $<$<BOOL:${FALCON_PACKAGE_NEEDS_LIBSMB2}>:FALCON_TEST_SMB_BROWSER>
)

# daemon.json 配置文件加载（config.cpp 直接编进测试目标）
add_executable(falcon_daemon_config_tests
    config_test.cpp
    ../src/daemon/config.cpp
)

target_link_libraries(falcon_daemon_config_tests
    PRIVATE
        falcon_daemon_rpc
        GTest::gtest
        GTest::gtest_main
)

target_include_directories(falcon_daemon_config_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_config_tests PRIVATE cxx_std_17)

include(GoogleTest)
gtest_discover_tests(falcon_daemon_rpc_tests
    TEST_FILTER "-JsonRpcServerPairingTest.WebConsoleScreensMatchFnosRealRpcBoundary")
gtest_discover_tests(falcon_daemon_rpc_tests
    TEST_FILTER "JsonRpcServerPairingTest.WebConsoleScreensMatchFnosRealRpcBoundary"
    PROPERTIES LABELS UI-UX-010)
gtest_discover_tests(falcon_daemon_config_tests)

add_executable(falcon_daemon_task_snapshot_tests
    download_task_snapshot_test.cpp
)
target_link_libraries(falcon_daemon_task_snapshot_tests
    PRIVATE
        falcon_daemon_rpc
        falcon_daemon_rpc_client
        GTest::gtest
        GTest::gtest_main
)
target_include_directories(falcon_daemon_task_snapshot_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_compile_features(falcon_daemon_task_snapshot_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_daemon_task_snapshot_tests PROPERTIES LABELS DLC-026)

add_executable(falcon_daemon_task_control_tests
    download_task_control_test.cpp
)
target_link_libraries(falcon_daemon_task_control_tests
    PRIVATE
        falcon_daemon_rpc
        GTest::gtest
        GTest::gtest_main
)
target_include_directories(falcon_daemon_task_control_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_compile_features(falcon_daemon_task_control_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_daemon_task_control_tests PROPERTIES LABELS DLC-027)

# 设备组注册中心（DDC-011）：成员表副本 + 授权表落盘重启恢复
add_executable(falcon_daemon_device_registry_tests
    device_registry_test.cpp
)
target_link_libraries(falcon_daemon_device_registry_tests
    PRIVATE
        falcon_daemon_rpc
        GTest::gtest
        GTest::gtest_main
)
target_include_directories(falcon_daemon_device_registry_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_compile_features(falcon_daemon_device_registry_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_daemon_device_registry_tests)

# P2SP 公告组件（§16.4）：swarm_announcer.cpp 直接编进测试目标（真实
# 网关经 SwarmAnnouncerGateway 接缝替换为 fake，无需 CURL/swarmd client）
add_executable(falcon_daemon_swarm_announcer_tests
    swarm_announcer_test.cpp
    swarm_announcer_test_part2.cpp
    ../src/daemon/swarm_announcer.cpp
)

target_link_libraries(falcon_daemon_swarm_announcer_tests
    PRIVATE
        falcon_daemon_rpc
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_daemon_swarm_announcer_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_swarm_announcer_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_daemon_swarm_announcer_tests
    DISCOVERY_TIMEOUT 30
)

# P2SP 入站数据服务（§10.3 阶段 2 增量 1）：swarm_data_service.cpp 直接编进
# 测试目标（零外部依赖，仅 socket），回环单测无需 daemon/swarmd。
# 需要 FileHasher（SHA256）——链 Falcon::protocols。
add_executable(falcon_daemon_swarm_data_service_tests
    swarm_data_service_test.cpp
    ../src/daemon/swarm_data_service.cpp
)

target_link_libraries(falcon_daemon_swarm_data_service_tests
    PRIVATE
        Falcon::protocols
        # config.hpp -> "daemon/daemon.hpp" 已随 libs/common 下沉，需经
        # falcon_daemon_core 取得 libs/common/include 的公开头路径
        falcon_daemon_core
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_daemon_swarm_data_service_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_swarm_data_service_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_daemon_swarm_data_service_tests
    DISCOVERY_TIMEOUT 30
)

# P2SP query source provider (P2SP-S3-001, p2sp-network.md 10.4 query
# injection): swarm_source_provider.cpp is compiled straight into the test
# target (nlohmann_json header-only dependency); a QueryFn fake drives the
# back-off semantics.
add_executable(falcon_daemon_swarm_source_provider_tests
    swarm_source_provider_test.cpp
    ../src/daemon/swarm_source_provider.cpp
)

target_link_libraries(falcon_daemon_swarm_source_provider_tests
    PRIVATE
        nlohmann_json::nlohmann_json
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_daemon_swarm_source_provider_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_swarm_source_provider_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_daemon_swarm_source_provider_tests
    DISCOVERY_TIMEOUT 30
)

# P2SP dynamic source joining (P2SP-S3-003, p2sp-segmented-pull.md §3):
# swarm_source_injector.cpp is compiled straight into the test target; a
# recording InjectFn drives the notification -> source routing with zero
# network (the puller's live registry is in-memory). Falcon::protocols
# supplies SegmentedPuller::is_sha256_hex (hash-form gate).
add_executable(falcon_daemon_swarm_source_injector_tests
    swarm_source_injector_test.cpp
    ../src/daemon/swarm_source_injector.cpp
    ../src/daemon/swarm_source_provider.cpp
)

target_link_libraries(falcon_daemon_swarm_source_injector_tests
    PRIVATE
        Falcon::protocols
        nlohmann_json::nlohmann_json
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_daemon_swarm_source_injector_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_swarm_source_injector_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_daemon_swarm_source_injector_tests
    DISCOVERY_TIMEOUT 30
)

# Task Storage Tests (requires SQLite3)
if(SQLite3_FOUND AND TARGET falcon_daemon_storage)
    add_executable(falcon_daemon_storage_tests
        task_storage_test.cpp
        task_storage_listener_test.cpp
        task_credential_store_test.cpp
        task_checkpoint_sqlite_conformance_test.cpp
    )

    target_link_libraries(falcon_daemon_storage_tests
        PRIVATE
            falcon_daemon_storage
            GTest::gtest
            GTest::gtest_main
    )

    target_include_directories(falcon_daemon_storage_tests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/tests/support
    )

    target_compile_features(falcon_daemon_storage_tests PRIVATE cxx_std_17)
    target_compile_definitions(falcon_daemon_storage_tests PRIVATE FALCON_HAS_SQLITE3)

    gtest_discover_tests(falcon_daemon_storage_tests)

    # JSON-RPC × TaskStorage 集成：历史任务经 RPC 可见、删除联动、批量控制落库
    find_package(Threads REQUIRED)
    add_executable(falcon_daemon_rpc_storage_tests
        json_rpc_storage_test.cpp
        search_service_test.cpp
    )

    target_link_libraries(falcon_daemon_rpc_storage_tests
        PRIVATE
            falcon_daemon_rpc
            GTest::gtest
            GTest::gtest_main
            Threads::Threads
    )

    target_include_directories(falcon_daemon_rpc_storage_tests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
    )

    target_compile_features(falcon_daemon_rpc_storage_tests PRIVATE cxx_std_17)

    gtest_discover_tests(falcon_daemon_rpc_storage_tests
        DISCOVERY_TIMEOUT 30
    )
endif()

# JSON-RPC 客户端 × 真实服务端回环集成（HTTP + WebSocket 事件流）
add_executable(falcon_daemon_rpc_client_tests
    json_rpc_client_test.cpp
    rpc_snapshots_test.cpp
    websocket_rpc_client_test.cpp
    websocket_rpc_client_test_part2.cpp
)

target_link_libraries(falcon_daemon_rpc_client_tests
    PRIVATE
        falcon_daemon_rpc
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_daemon_rpc_client_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_daemon_rpc_client_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_daemon_rpc_client_tests
    DISCOVERY_TIMEOUT 30
)

# ============================================================================
# Additional coverage tests (appended; targets above are unchanged)
# ============================================================================

find_package(Threads REQUIRED)

# Extended JSON-RPC server coverage: HTTP layer + every RPC method.
add_executable(falcon_daemon_rpc_coverage_tests
    json_rpc_server_coverage_test.cpp
    json_rpc_server_coverage_test_part2.cpp
    json_rpc_server_coverage_test_part3.cpp
    json_rpc_server_strong_identity_test.cpp
    pairing_identity_test.cpp
    connection_fallback_test.cpp
    account_device_store_test.cpp
    json_rpc_p2sp_integration_test.cpp
    transfer_identity_route_test.cpp
)

target_link_libraries(falcon_daemon_rpc_coverage_tests
    PRIVATE
        falcon_daemon_rpc
        Falcon::protocols
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_daemon_rpc_coverage_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_SOURCE_DIR}/libs/protocols/tests/unit
)

target_compile_features(falcon_daemon_rpc_coverage_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_daemon_rpc_coverage_tests
    TEST_FILTER "*-JsonRpcCoverageTest.FalconNativeTaskContractMatchesClientMethods"
    DISCOVERY_TIMEOUT 30
)

gtest_discover_tests(falcon_daemon_rpc_coverage_tests
    TEST_FILTER "JsonRpcCoverageTest.FalconNativeTaskContractMatchesClientMethods"
    PROPERTIES LABELS DLC-003
    DISCOVERY_TIMEOUT 30
)

if(NOT WIN32)
    # DaemonManager lifecycle: run loop, pid files, daemonize() and signal
    # handling in forked children (POSIX only).
    add_executable(falcon_daemon_lifecycle_tests
        daemon_lifecycle_test.cpp
    )

    target_link_libraries(falcon_daemon_lifecycle_tests
        PRIVATE
            falcon_daemon_rpc
            GTest::gtest
            GTest::gtest_main
            Threads::Threads
    )

    target_include_directories(falcon_daemon_lifecycle_tests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
    )

    target_compile_features(falcon_daemon_lifecycle_tests PRIVATE cxx_std_17)

    gtest_discover_tests(falcon_daemon_lifecycle_tests
        DISCOVERY_TIMEOUT 30
    )

    # main.cpp integration: run the real falcon-daemon binary with various
    # argument sets and assert exit codes / output (POSIX only).
    add_executable(falcon_daemon_main_tests
        main_integration_test.cpp
        main_integration_test_part2.cpp
        mcp_main_integration_test.cpp
    )

    target_link_libraries(falcon_daemon_main_tests
        PRIVATE
            GTest::gtest
            GTest::gtest_main
            Threads::Threads
    )

    # 直连 task db 预置恢复记录的用例需要 sqlite3（缺失时该用例跳过）
    if(SQLite3_FOUND)
        target_link_libraries(falcon_daemon_main_tests PRIVATE SQLite::SQLite3)
        target_compile_definitions(falcon_daemon_main_tests PRIVATE FALCON_HAS_SQLITE3)
    endif()

    target_compile_features(falcon_daemon_main_tests PRIVATE cxx_std_17)

    target_compile_definitions(falcon_daemon_main_tests PRIVATE
        FALCON_DAEMON_BIN="$<TARGET_FILE:falcon-daemon>"
        FALCON_MCP_BIN="$<TARGET_FILE:falcon-mcp>"
    )
    add_dependencies(falcon_daemon_main_tests falcon-mcp)

    gtest_discover_tests(falcon_daemon_main_tests
        DISCOVERY_TIMEOUT 30
    )

    # Swarm daemon e2e（§16.6 铁律真二进制验收，POSIX-only）：本 target 在此
    # 无条件注册（daemon tests 子目录先于 swarmd 子目录处理，届时
    # falcon_swarm_client 尚不存在）；链接与 FALCON_SWARMD_BIN/FALCON_DAEMON_BIN/
    # FALCON_SWARM_E2E_ENABLED 定义由根 CMakeLists 在 swarmd 之后事后补注入
    # （与 FALCON_HAS_SWARM 补链同款形态）。宏缺席时编译为单 skip 占位。
    add_executable(falcon_daemon_swarm_e2e_tests
        swarm_daemon_e2e_test.cpp
        swarm_daemon_e2e_test_part2.cpp
    )

    target_link_libraries(falcon_daemon_swarm_e2e_tests
        PRIVATE
            GTest::gtest
            GTest::gtest_main
            Threads::Threads
    )

    target_compile_features(falcon_daemon_swarm_e2e_tests PRIVATE cxx_std_17)

    gtest_discover_tests(falcon_daemon_swarm_e2e_tests
        DISCOVERY_TIMEOUT 30
    )
endif()

# DLC-104k: test-only legacy session harness lives outside installed headers
get_property(_test_include_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_tt IN LISTS _test_include_targets)
    target_include_directories(${_tt} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/tests/support")
endforeach()

# DLC-106g: daemon uses download SDK, per-engine source/store; RPC create/recover/shutdown
find_package(Python3 COMPONENTS Interpreter QUIET)
if(Python3_Interpreter_FOUND AND TARGET falcon-daemon)
    add_test(NAME DLC106g.DaemonSdkCreateRecoverShutdown
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/daemon_sdk_lifecycle_test.py"
                "$<TARGET_FILE:falcon-daemon>" "${CMAKE_CURRENT_SOURCE_DIR}/../src/main.cpp")
    set_tests_properties(DLC106g.DaemonSdkCreateRecoverShutdown PROPERTIES LABELS DLC-106g)
endif()

# DLC-105d: real process interruption before publish / after commit before DB update
if(TARGET falcon-daemon AND TARGET falcon_daemon_storage AND TARGET Python3::Interpreter)
    add_executable(dlc105d_crash_helper dlc105d_crash_helper.cpp)
    target_link_libraries(dlc105d_crash_helper PRIVATE falcon_daemon_storage Falcon::core Falcon::protocols)
    target_include_directories(dlc105d_crash_helper PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/protocols)
    target_compile_features(dlc105d_crash_helper PRIVATE cxx_std_17)
    add_test(NAME DLC105d.DaemonInterruptedCommitRecovery
        COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/daemon_interrupted_commit_test.py"
                "$<TARGET_FILE:falcon-daemon>" "$<TARGET_FILE:dlc105d_crash_helper>")
    set_tests_properties(DLC105d.DaemonInterruptedCommitRecovery PROPERTIES LABELS DLC-105d RUN_SERIAL TRUE TIMEOUT 240)
elseif(TARGET falcon-daemon AND TARGET falcon_daemon_storage)
    find_package(Python3 COMPONENTS Interpreter QUIET)
    if(Python3_Interpreter_FOUND)
        add_executable(dlc105d_crash_helper dlc105d_crash_helper.cpp)
        target_link_libraries(dlc105d_crash_helper PRIVATE falcon_daemon_storage Falcon::core Falcon::protocols)
        target_include_directories(dlc105d_crash_helper PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
            ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/protocols)
        target_compile_features(dlc105d_crash_helper PRIVATE cxx_std_17)
        add_test(NAME DLC105d.DaemonInterruptedCommitRecovery
            COMMAND ${Python3_EXECUTABLE} "${CMAKE_CURRENT_SOURCE_DIR}/daemon_interrupted_commit_test.py"
                    "$<TARGET_FILE:falcon-daemon>" "$<TARGET_FILE:dlc105d_crash_helper>")
        set_tests_properties(DLC105d.DaemonInterruptedCommitRecovery PROPERTIES LABELS DLC-105d RUN_SERIAL TRUE TIMEOUT 240)
    endif()
endif()
