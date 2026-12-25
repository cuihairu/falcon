cmake_minimum_required(VERSION 3.15)

# ============================================================================
# falcon-swarmd：P2SP swarm 目录服务器 + 节点侧客户端库
# （docs/developer/p2sp-network.md §12 阶段 0）
#
# 守卫链：缺基础 target（daemon 包拆出的 falcon_ws_protocol /
# falcon_daemon_core）或缺 OpenSSL 时整包优雅跳过——线协议签名
# （Ed25519，§8.1）是协议存在前提，无降级形态。
# ============================================================================

# 基础 target 来自 falcon-daemon 包（依赖 FALCON_BUILD_DAEMON=ON）。
# 此文件仅在根 CMakeLists 的 FALCON_BUILD_DAEMON AND FALCON_BUILD_SWARMD
# 守卫内被 add_subdirectory，但双保险防御显式包含本目录的场景。
if(NOT TARGET falcon_ws_protocol OR NOT TARGET falcon_daemon_core)
    message(WARNING
        "falcon-swarmd requires targets falcon_ws_protocol / falcon_daemon_core "
        "from the falcon-daemon package (FALCON_BUILD_DAEMON=ON): skipped")
    return()
endif()

# Ed25519（EVP 便携 API）+ SHA-256：签名与指纹的硬依赖
find_package(OpenSSL QUIET)
if(NOT TARGET OpenSSL::Crypto)
    message(WARNING
        "OpenSSL not found: falcon-swarmd targets will be skipped "
        "(swarm wire protocol requires Ed25519 signing, no fallback)")
    return()
endif()

find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    message(WARNING
        "nlohmann_json not found: falcon-swarmd targets will be skipped")
    return()
endif()

message(STATUS "falcon-swarmd targets enabled")

# ============================================================================
# 公共层：线协议常量/编码定案 + Ed25519 密码学（§7-§9 单一事实源）
# ============================================================================
add_library(falcon_swarm_common STATIC
    src/common/swarm_crypto.cpp
    src/common/swarm_crypto.hpp
    src/common/swarm_protocol.cpp
    src/common/swarm_protocol.hpp
    src/common/swarm_relay_proto.cpp
    src/common/swarm_relay_proto.hpp
)

target_link_libraries(falcon_swarm_common
    PUBLIC
        Falcon::core
        nlohmann_json::nlohmann_json
        OpenSSL::Crypto
)

# NOMINMAX：windows.h 的 min/max 函数式宏污染 std::min/std::max/numeric_limits
# （批 2 CI Qt6 Windows 红面 C2589——main.cpp numeric_limits::max()）；PUBLIC
# 传递让同包消费 target 一并免疫。
target_compile_definitions(falcon_swarm_common PUBLIC NOMINMAX)

target_include_directories(falcon_swarm_common
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(falcon_swarm_common PRIVATE cxx_std_17)

# ============================================================================
# Rendezvous 服务端：状态/handlers/限频/传输层（阶段 0 全部面）
# ============================================================================
add_library(falcon_swarm_rdv STATIC
    src/rdv/swarm_rate_limiter.cpp
    src/rdv/swarm_rate_limiter.hpp
    src/rdv/swarm_relay_endpoint.cpp
    src/rdv/swarm_relay_endpoint.hpp
    src/rdv/swarm_relay_state.cpp
    src/rdv/swarm_relay_state.hpp
    src/rdv/swarm_rpc_handlers.cpp
    src/rdv/swarm_rpc_handlers.hpp
    src/rdv/swarm_rpc_server.cpp
    src/rdv/swarm_rpc_server.hpp
    src/rdv/swarm_rdv_state.cpp
    src/rdv/swarm_rdv_state.hpp
    # 配置加载编进 rendezvous 库（可执行已链该库）——单测可链接直达
    src/swarmd_config.cpp
    src/swarmd_config.hpp
)

# falcon_ws_protocol：RFC 6455 帧协议层（daemon 包拆出的共享库）
# falcon_daemon_core：swarmd_config 的 get_default_config_dir（PRIVATE——
# 仅实现符号依赖，不进公共头）
target_link_libraries(falcon_swarm_rdv
    PUBLIC
        falcon_swarm_common
        falcon_ws_protocol
    PRIVATE
        falcon_daemon_core
)

target_include_directories(falcon_swarm_rdv
    PUBLIC
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(falcon_swarm_rdv PRIVATE cxx_std_17)

# ============================================================================
# 客户端：节点侧 SwarmClient（注册/心跳/查询/退订 + WS 收订）
# HTTP 通道走 libcurl；CURL 缺席只跳过 client（rendezvous + 二进制照建）。
# ============================================================================
find_package(CURL QUIET)
if(TARGET CURL::libcurl)
    add_library(falcon_swarm_client STATIC
        src/client/swarm_client.cpp
        src/client/swarm_client.hpp
        src/client/swarm_http_client.cpp
        src/client/swarm_http_client.hpp
        src/client/swarm_key_store.cpp
        src/client/swarm_key_store.hpp
        src/client/swarm_ws_subscriber.cpp
        src/client/swarm_ws_subscriber.hpp
        src/client/swarm_relay_client.cpp
        src/client/swarm_relay_client.hpp
        src/client/swarm_device_channel.cpp
        src/client/swarm_device_channel.hpp
    )

    target_link_libraries(falcon_swarm_client
        PUBLIC
            falcon_swarm_common
        PRIVATE
            falcon_ws_protocol
            CURL::libcurl
    )

    target_compile_features(falcon_swarm_client PRIVATE cxx_std_17)

    # 受认证信令缝（DDC-003a）：falcon::net::ISignalingChannel 的 relay
    # 背书实现——只依赖 protocols 的公共头（device_channel.hpp，无
    # libdatachannel 符号），protocols 包缺席时整体不进库
    # DLC-107g: the relay signalling seam depends on the legacy net sources.
    if(TARGET falcon_protocols AND FALCON_ENABLE_PROTOCOLS_NET)
        target_sources(falcon_swarm_client PRIVATE
            src/client/relay_signaling_channel.cpp
            src/client/relay_signaling_channel.hpp
        )
        target_link_libraries(falcon_swarm_client PUBLIC falcon_protocols)
    endif()
else()
    message(STATUS "CURL not found: falcon_swarm_client skipped "
                   "(rendezvous + falcon-swarmd binary still built)")
endif()

# ============================================================================
# 跨机打洞验收对端（DDC-002）：持久身份 + rdv 注册/心跳 + relay 受认证
# 信令互换候选 + PunchSession 真 UDP 打洞。依赖 client（含信令缝）与
# protocols（peer_punch）——两者缺席即不编（与 client 同守卫链）。
# ============================================================================
if(TARGET falcon_swarm_client AND TARGET falcon_protocols AND FALCON_ENABLE_PROTOCOLS_NET)
    # The acceptance peers/drivers below use POSIX signal/poll primitives and
    # are exercised by the Linux two-machine acceptance workflow. Keep them
    # out of MSVC builds.
    if(NOT WIN32)
        add_executable(falcon-punch-peer tools/punch_peer_main.cpp)
        target_link_libraries(falcon-punch-peer PRIVATE falcon_swarm_client)
        target_compile_features(falcon-punch-peer PRIVATE cxx_std_17)

        add_executable(falcon-channel-driver tools/channel_driver_main.cpp)
        target_link_libraries(falcon-channel-driver PRIVATE falcon_swarm_client)
        target_compile_features(falcon-channel-driver PRIVATE cxx_std_17)
    endif()

    # 邀请入组验收驱动（DDC-007b）：跨机真加密信道（relay 信令 + DTLS）
    # 走邀请握手三幕剧本（有效入组/烧码复用与新邀请诚实证明）
    add_executable(falcon-invite-driver tools/invite_driver_main.cpp)
    target_link_libraries(falcon-invite-driver PRIVATE falcon_swarm_client)
    target_compile_features(falcon-invite-driver PRIVATE cxx_std_17)

    # 硬件设备码验收工具（DDC-006a）：指纹采集 → 派生身份 → 展示码
    add_executable(falcon-device-id tools/device_id_main.cpp)
    target_link_libraries(falcon-device-id PRIVATE falcon_protocols)
    target_compile_features(falcon-device-id PRIVATE cxx_std_17)
endif()

# ============================================================================
# 可执行：falcon-swarmd（配置 + main；链 rendezvous 与 daemon 包拆出的 core）
# ============================================================================
add_executable(falcon-swarmd
    src/main.cpp
)

target_link_libraries(falcon-swarmd
    PRIVATE
        falcon_swarm_rdv
        falcon_daemon_core
)

target_compile_features(falcon-swarmd PRIVATE cxx_std_17)

# ============================================================================
# 安装（daemon 包同形制：GNUInstallDirs BINDIR）
# ============================================================================
include(GNUInstallDirs)

install(TARGETS falcon-swarmd
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# ============================================================================
# Tests（GTest 在位才编；与 daemon 包同守卫形制）
# ============================================================================
if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
