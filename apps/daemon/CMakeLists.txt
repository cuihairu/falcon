cmake_minimum_required(VERSION 3.15)

# The product version comes from cmake/FalconVersion.cmake, which reads
# FALCON_VERSION_STRING in libs/core/include/falcon/version.hpp. Keeping this
# project version aligned with the core header prevents MCP/daemon version drift.
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/FalconVersion.cmake)

project(falcon-daemon
    VERSION ${FALCON_PROJECT_VERSION}
    DESCRIPTION "Falcon download daemon service"
    LANGUAGES CXX
)

# ============================================================================
# Dependencies
# ============================================================================

# JSON (required for Falcon JSON-RPC daemon)
find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    message(WARNING "nlohmann_json not found: falcon-daemon targets will be skipped")
endif()

# SQLite3 for task persistence
find_package(SQLite3 QUIET)
if(SQLite3_FOUND)
    message(STATUS "SQLite3 found: ${SQLite3_VERSION}")
else()
    message(STATUS "SQLite3 not found: task persistence will be disabled")
endif()

# 基础共享库（falcon_ws_protocol / falcon_daemon_core / falcon_daemon_rpc_client）
# 已下沉至 libs/common，回收站落在上游的 libs/task_files，均由根 CMakeLists 统一引入。

if(nlohmann_json_FOUND)
    # ============================================================================
    # 可执行文件
    # ============================================================================

    add_library(falcon_daemon_rpc STATIC
        src/rpc/json_rpc_server.cpp
        src/rpc/json_rpc_server.hpp
        src/rpc/json_rpc_server_detail.hpp
        src/rpc/rpc_dispatch_result.hpp
        src/rpc/json_rpc_server_dispatch.cpp
        src/rpc/mcp_server.cpp
        src/rpc/mcp_server.hpp
        src/rpc/web_console_assets.cpp
        src/rpc/web_console_assets.hpp
        src/rpc/browse_service.cpp
        src/rpc/browse_service.hpp
        src/rpc/search_service.cpp
        src/rpc/search_service.hpp
        src/rpc/pairing_service.cpp
        src/rpc/pairing_service.hpp
        src/rpc/device_registry_service.cpp
        src/rpc/connects_group_store.cpp
        src/rpc/connects_permission_store.cpp
        src/rpc/device_registry_service.hpp
        src/rpc/device_connection_service.cpp
        src/rpc/device_connection_service.hpp
        src/rpc/account_device_store.cpp
        src/rpc/account_device_store.hpp
        src/rpc/transfer_service.cpp
        src/rpc/transfer_service.hpp
        src/rpc/rpc_transfer_transport.cpp
        src/rpc/rpc_transfer_transport.hpp
    )

    # MCP initialize serverInfo.version 单一事实源 = 本包 project(VERSION)：
    # 构建期注入（沿 falcon-cli FALCON_CLI_VERSION / falcon-mcp
    # FALCON_MCP_VERSION 先例；选注入而非生成头文件——同款机制仓内已有
    # 两处，免新增 configure_file 模板与生成目录 include 路径）。经
    # mcp_server_version() 访问器暴露，测试引用同一访问器做一致性钉子。
    target_compile_definitions(falcon_daemon_rpc PRIVATE
        FALCON_DAEMON_VERSION="${PROJECT_VERSION}"
    )

    # Task storage library (requires SQLite3)
    if(SQLite3_FOUND)
        add_library(falcon_daemon_storage STATIC
            src/storage/task_storage.cpp
            src/storage/task_storage.hpp
            src/storage/task_credential_store.cpp
            src/storage/task_credential_store.hpp
            src/storage/task_storage_listener.cpp
            src/storage/task_storage_listener.hpp
            src/storage/task_checkpoint_writer.cpp
            src/storage/task_checkpoint_writer.hpp
        )

        target_link_libraries(falcon_daemon_storage
            PUBLIC
                Falcon::core
                nlohmann_json::nlohmann_json
        )

        if(TARGET SQLite::SQLite3)
            target_link_libraries(falcon_daemon_storage PUBLIC SQLite::SQLite3)
        elseif(TARGET SQLite3::SQLite3)
            target_link_libraries(falcon_daemon_storage PUBLIC SQLite3::SQLite3)
        else()
            target_include_directories(falcon_daemon_storage PUBLIC ${SQLite3_INCLUDE_DIRS})
            target_link_libraries(falcon_daemon_storage PUBLIC ${SQLite3_LIBRARIES})
        endif()

        target_include_directories(falcon_daemon_storage
            PUBLIC
                ${CMAKE_CURRENT_SOURCE_DIR}/src
        )

        target_compile_features(falcon_daemon_storage PRIVATE cxx_std_17)
        target_compile_definitions(falcon_daemon_storage PUBLIC FALCON_HAS_SQLITE3)
    endif()

    add_library(falcon_daemon_application STATIC
        src/application/task_file_repository.cpp
        src/application/task_file_repository.hpp
        src/application/task_query_service.cpp
        src/application/download_task_service.cpp
        src/application/download_task_service.hpp
        src/daemon/daemon_lifecycle.cpp
        src/daemon/daemon_lifecycle.hpp
        src/daemon/task_recovery_service.hpp
    )
    target_link_libraries(falcon_daemon_application PUBLIC Falcon::core falcon_task_files)
    target_include_directories(falcon_daemon_application PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src)
    target_compile_features(falcon_daemon_application PRIVATE cxx_std_17)
    if(TARGET falcon_daemon_storage)
        target_sources(falcon_daemon_application PRIVATE
            src/daemon/task_recovery_service.cpp)
        target_link_libraries(falcon_daemon_application PUBLIC
            falcon_daemon_storage)
    endif()

    target_link_libraries(falcon_daemon_rpc
        PUBLIC
            falcon_daemon_application
            Falcon::core
            Falcon::connects
            Falcon::protocols
            # Web 端目录浏览（todo NAS-011）：IResourceBrowser/BrowserFactory
            Falcon::storage
            # 资源搜索（falcon.search）：ResourceSearchManager SPI 门面
            # （无第三方依赖；实际 provider 由 resource_search 插件 dlopen）
            Falcon::drives
            nlohmann_json::nlohmann_json
            falcon_ws_protocol
            falcon_daemon_core
            falcon_task_files
    )

    if(TARGET falcon_daemon_rpc_client)
        target_link_libraries(falcon_daemon_rpc PUBLIC falcon_daemon_rpc_client)
    endif()

    # Link storage to RPC if available
    if(TARGET falcon_daemon_storage)
        target_link_libraries(falcon_daemon_rpc PUBLIC falcon_daemon_storage)
    endif()

    target_include_directories(falcon_daemon_rpc
        PUBLIC
            ${CMAKE_CURRENT_SOURCE_DIR}/src
    )

    target_compile_features(falcon_daemon_rpc PRIVATE cxx_std_17)

    # swarm_announcer 挂可执行目标而非 falcon_daemon_core——真实网关依赖
    # falcon_swarm_client（CURL），core 库保持零 CURL 依赖；两个复用客户端
    # 由 libs/clients 提前声明，本目标在此显式链接并按可用性定义能力宏
    # （ARCH-026；关闭账号或 swarm 时无隐式链接/宏）。
    # swarm_data_service（P2SP 阶段 2 增量 1，§10.3 入站只读 HTTP 数据服务）
    # 同挂可执行目标：零外部依赖（仅 POSIX/Winsock socket），随 daemon 启动；
    # 与 swarm_announcer 一起构成 P2SP 数据面（公告 + 服务）。
    add_executable(falcon-daemon
        src/main.cpp
        src/daemon/config.cpp
        src/daemon/swarm_announcer.cpp
        src/daemon/swarm_announcer.hpp
        src/daemon/swarm_source_provider.cpp
        src/daemon/swarm_source_provider.hpp
        src/daemon/swarm_source_injector.cpp
        src/daemon/swarm_source_injector.hpp
        src/daemon/swarm_data_service.cpp
        src/daemon/swarm_data_service.hpp
    )

    target_link_libraries(falcon-daemon
        PRIVATE
            Falcon::download
            falcon_daemon_rpc
            falcon_daemon_application
            # daemon.cpp 拆出后不再经 falcon_daemon_rpc 携带，显式链接
            falcon_daemon_core
    )

    # Link task storage if available
    if(TARGET falcon_daemon_storage)
        target_link_libraries(falcon-daemon PRIVATE falcon_daemon_storage)
        target_compile_definitions(falcon-daemon PRIVATE FALCON_HAS_SQLITE3)
    endif()

    # 显式声明跨应用复用客户端（ARCH-026）
    if(TARGET falcon_account_device_client)
        target_link_libraries(falcon-daemon PRIVATE falcon_account_device_client)
        target_compile_definitions(falcon-daemon PRIVATE FALCON_HAS_ACCOUNT=1)
    endif()
    if(TARGET falcon_swarm_client)
        target_link_libraries(falcon-daemon PRIVATE falcon_swarm_client)
        target_compile_definitions(falcon-daemon PRIVATE FALCON_HAS_SWARM=1)
    endif()

    # Optional: spdlog for logging
    find_package(spdlog QUIET)
    if(spdlog_FOUND)
        target_link_libraries(falcon-daemon PRIVATE spdlog::spdlog)
        target_compile_definitions(falcon-daemon PRIVATE FALCON_USE_SPDLOG)
    endif()

    target_compile_features(falcon-daemon PRIVATE cxx_std_17)

    # ============================================================================
    # MCP stdio 薄壳（falcon-mcp，阶段 2 增量 2）
    # ============================================================================

    # 桥层：stdin 行协议 ↔ daemon /mcp。仅依赖 nlohmann json + CURL，
    # 不链 libfalcon-core（设计文档 §4：避免第二个进程内引擎形态）。
    # 传输经 HttpPostFn 注入——curl 实现（mcp_curl_post）与单测 fake
    # 走同一桥逻辑。
    if(CURL_FOUND)
        add_library(falcon_daemon_mcp_stdio STATIC
            tools/mcp_stdio.cpp
            tools/mcp_stdio.hpp
            tools/mcp_curl_post.cpp
            tools/mcp_curl_post.hpp
        )

        target_link_libraries(falcon_daemon_mcp_stdio
            PUBLIC
                nlohmann_json::nlohmann_json
                CURL::libcurl
        )

        target_include_directories(falcon_daemon_mcp_stdio
            PUBLIC
                ${CMAKE_CURRENT_SOURCE_DIR}/tools
        )

        target_compile_features(falcon_daemon_mcp_stdio PRIVATE cxx_std_17)

        add_executable(falcon-mcp tools/falcon-mcp.cpp)
        target_link_libraries(falcon-mcp PRIVATE falcon_daemon_mcp_stdio)
        target_compile_features(falcon-mcp PRIVATE cxx_std_17)
        target_compile_definitions(falcon-mcp
            PRIVATE FALCON_MCP_VERSION="${PROJECT_VERSION}")
    endif()

    # ============================================================================
    # 安装
    # ============================================================================

    include(GNUInstallDirs)

    install(TARGETS falcon-daemon
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    )

    if(TARGET falcon-mcp)
        install(TARGETS falcon-mcp
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        )
    endif()

    # ============================================================================
    # 测试
    # ============================================================================

    if(FALCON_BUILD_TESTS)
        add_subdirectory(tests)
    endif()
endif()
