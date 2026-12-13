cmake_minimum_required(VERSION 3.15)

project(libfalcon-common
    VERSION 0.1.0
    DESCRIPTION "Falcon shared RPC client, WebSocket protocol, daemon core, and trash store"
    LANGUAGES CXX
)

if(MSVC)
    add_compile_options(/utf-8)
endif()

if(BUILD_SHARED_LIBS)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

include(GNUInstallDirs)

# 本包是 monorepo 内部共享库（daemon/desktop/swarmd 消费，随应用一起交付），
# 不提供 vcpkg 独立端口形态；因此没有 core/protocols 那套「独立 configure
# 自足块」，安装规则直接挂根部的 FalconTargets 单体导出集。

# ============================================================================
# 1. RFC 6455 WebSocket 帧协议层（零外部依赖）
# ============================================================================
add_library(falcon_ws_protocol STATIC
    src/websocket_frame.cpp
    include/rpc/websocket_frame.hpp
)
add_library(Falcon::ws_protocol ALIAS falcon_ws_protocol)

target_include_directories(falcon_ws_protocol
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(falcon_ws_protocol PUBLIC cxx_std_17)

find_package(nlohmann_json QUIET)

# ============================================================================
# 2. DaemonManager（守护化/信号/pid 文件/停机排水；仅依赖 Falcon::core）
# ============================================================================
add_library(falcon_daemon_core STATIC
    src/daemon.cpp
    include/daemon/daemon.hpp
)
add_library(Falcon::daemon_core ALIAS falcon_daemon_core)

target_link_libraries(falcon_daemon_core
    PUBLIC
        Falcon::core
)

target_include_directories(falcon_daemon_core
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
)

target_compile_features(falcon_daemon_core PUBLIC cxx_std_17)

# ============================================================================
# 4. RPC 客户端 + aria2 快照转换 + WebSocket 事件流客户端
# ============================================================================
if(nlohmann_json_FOUND AND CURL_FOUND)
    add_library(falcon_daemon_rpc_client STATIC
        src/json_rpc_client.cpp
        include/rpc/json_rpc_client.hpp
        include/rpc/contracts.hpp
        include/rpc/progress_notification_codec.hpp
        src/progress_notification_codec.cpp
        src/aria2_snapshots.cpp
        include/rpc/aria2_snapshots.hpp
        src/websocket_rpc_client.cpp
        include/rpc/websocket_rpc_client.hpp
    )
    add_library(Falcon::rpc_client ALIAS falcon_daemon_rpc_client)

    target_link_libraries(falcon_daemon_rpc_client
        PUBLIC
            Falcon::core
            nlohmann_json::nlohmann_json
            CURL::libcurl
            falcon_ws_protocol
    )

    target_include_directories(falcon_daemon_rpc_client
        PUBLIC
            $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
            $<INSTALL_INTERFACE:include>
    )

    target_compile_features(falcon_daemon_rpc_client PUBLIC cxx_std_17)
endif()

# ============================================================================
# 5. 导出名（与其他 lib 同款：EXPORT_NAME 让消费方写 Falcon::rpc_client，
#    而不是 Falcon::falcon_daemon_rpc_client）
# ============================================================================

set_target_properties(falcon_ws_protocol PROPERTIES EXPORT_NAME ws_protocol)
set_target_properties(falcon_daemon_core PROPERTIES EXPORT_NAME daemon_core)
if(TARGET falcon_daemon_rpc_client)
    set_target_properties(falcon_daemon_rpc_client PROPERTIES EXPORT_NAME rpc_client)
endif()

# ============================================================================
# 6. 安装规则
#
# 头文件按 include/ 下两组目录安装（rpc/ daemon/），与库内
# PUBLIC include 前缀一致；三个 target 同挂根部 FalconTargets 导出集，
# 使 falcon_daemon_rpc（应用侧静态库）的导出闭包不留悬空引用。
# ============================================================================

install(TARGETS
    falcon_ws_protocol
    falcon_daemon_core
    EXPORT FalconTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

if(TARGET falcon_daemon_rpc_client)
    install(TARGETS falcon_daemon_rpc_client
        EXPORT FalconTargets
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    )
endif()

install(DIRECTORY include/rpc include/daemon
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

