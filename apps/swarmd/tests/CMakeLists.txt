# ============================================================================
# falcon-swarmd Tests
#
# 两个目标：
#   falcon_swarm_unit_tests     —— 线协议对拍（canonical/RFC 8032 向量）+
#                                  限频器（虚拟时钟）+ 服务器状态（注入 now）
#   falcon_swarm_loopback_tests —— 真 socket 回环：HTTP/WS/错误路径/限频
#
# 两者都链 falcon_swarm_rdv（SwarmRendezvousState/SwarmRateLimiter 编在其中，
# PUBLIC 传递 falcon_swarm_common 与 falcon_ws_protocol 的头与库）。
# ============================================================================

cmake_minimum_required(VERSION 3.15)

find_package(GTest QUIET)
if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping falcon-swarmd tests")
    return()
endif()

find_package(Threads REQUIRED)

include(GoogleTest)
enable_testing()

add_executable(falcon_swarm_unit_tests
    swarm_unit_tests.cpp
    swarm_unit_tests_part2.cpp
    swarm_config_test.cpp
    swarm_relay_unit_tests.cpp
)

target_link_libraries(falcon_swarm_unit_tests
    PRIVATE
        falcon_swarm_rdv
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_swarm_unit_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_swarm_unit_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_swarm_unit_tests
    DISCOVERY_TIMEOUT 30
)

# relay 回环腿链 falcon_swarm_client（SwarmRelayClient 在其中；CURL 缺席
# 时该 target 不存在，整腿退场——与 client_tests 同守卫形制）
set(FALCON_SWARM_LOOPBACK_RELAY_SOURCES "")
if(TARGET falcon_swarm_client)
    list(APPEND FALCON_SWARM_LOOPBACK_RELAY_SOURCES
        swarm_relay_loopback_test.cpp
    )
    # DLC-107g: the signalling-seam test exercises the legacy net channel.
    if(FALCON_ENABLE_PROTOCOLS_NET)
        list(APPEND FALCON_SWARM_LOOPBACK_RELAY_SOURCES
            relay_signaling_test.cpp
        )
    endif()
endif()

# 受认证信令缝 × 真数据通道集成腿（DDC-003a × DDC-002b）：falcon_protocols
# 与 LibDataChannel 双双在位才编。LibDataChannel 的 imported target 是
# 目录作用域的（libs/protocols 里 find_package 的不可见），本目录自取。
find_package(LibDataChannel CONFIG QUIET)
set(FALCON_SWARM_LOOPBACK_RELAY_E2E_SOURCES "")
if(TARGET falcon_swarm_client AND TARGET falcon_protocols
        AND TARGET LibDataChannel::LibDataChannel AND FALCON_ENABLE_PROTOCOLS_NET)
    list(APPEND FALCON_SWARM_LOOPBACK_RELAY_E2E_SOURCES
        relay_signaling_channel_e2e_test.cpp
    )
endif()

add_executable(falcon_swarm_loopback_tests
    swarm_rdv_loopback_test.cpp
    swarm_rdv_loopback_test_part2.cpp
    swarm_rpc_transport_test.cpp
    ${FALCON_SWARM_LOOPBACK_RELAY_SOURCES}
    ${FALCON_SWARM_LOOPBACK_RELAY_E2E_SOURCES}
    swarm_rdv_harness.hpp
)

target_link_libraries(falcon_swarm_loopback_tests
    PRIVATE
        falcon_swarm_rdv
        $<$<BOOL:$<TARGET_EXISTS:falcon_swarm_client>>:falcon_swarm_client>
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

# 集成腿的库闭包：DeviceChannelSession/PeerPunch 实现 + rtc 符号
#（falcon_protocols PRIVATE 链 LibDataChannel，静态库 PRIVATE 依赖仍上
# 消费方链接线）
if(FALCON_SWARM_LOOPBACK_RELAY_E2E_SOURCES)
    target_link_libraries(falcon_swarm_loopback_tests
        PRIVATE
            falcon_protocols
            LibDataChannel::LibDataChannel
    )
endif()

target_include_directories(falcon_swarm_loopback_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_swarm_loopback_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_swarm_loopback_tests
    DISCOVERY_TIMEOUT 30
)

# ============================================================================
# SwarmClient × 回环 Rendezvous（client 库在位才编——CURL 缺席时跳过）
# ============================================================================
if(TARGET falcon_swarm_client)
    add_executable(falcon_swarm_client_tests
        swarm_client_test.cpp
        swarm_rdv_harness.hpp
    )

    target_link_libraries(falcon_swarm_client_tests
        PRIVATE
            falcon_swarm_client
            falcon_swarm_rdv
            GTest::gtest
            GTest::gtest_main
            Threads::Threads
    )

    target_include_directories(falcon_swarm_client_tests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
    )

    target_compile_features(falcon_swarm_client_tests PRIVATE cxx_std_17)

    gtest_discover_tests(falcon_swarm_client_tests
        DISCOVERY_TIMEOUT 30
    )
endif()

# ============================================================================
# 真二进制 e2e（fork+execv，POSIX-only；Windows 编译面由其余三目标覆盖）
# ============================================================================
if(TARGET falcon_swarm_client AND NOT WIN32)
    # relay e2e 的 B 端辅助进程（被动节点：注册 + relay 绑定 + 密文回显）
    add_executable(falcon-swarm-relay-peer
        swarm_relay_peer.cpp
    )

    target_link_libraries(falcon-swarm-relay-peer
        PRIVATE
            falcon_swarm_client
            falcon_swarm_rdv
            GTest::gtest
            Threads::Threads
    )

    target_include_directories(falcon-swarm-relay-peer
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
            ${CMAKE_CURRENT_SOURCE_DIR}
    )

    target_compile_features(falcon-swarm-relay-peer PRIVATE cxx_std_17)

    add_executable(falcon_swarm_e2e_tests
        swarm_e2e_test.cpp
        swarm_relay_e2e_test.cpp
        swarm_rdv_harness.hpp
    )

    target_link_libraries(falcon_swarm_e2e_tests
        PRIVATE
            falcon_swarm_client
            falcon_swarm_rdv
            GTest::gtest
            GTest::gtest_main
            Threads::Threads
    )

    target_include_directories(falcon_swarm_e2e_tests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
            ${CMAKE_CURRENT_SOURCE_DIR}
    )

    target_compile_features(falcon_swarm_e2e_tests PRIVATE cxx_std_17)

    target_compile_definitions(falcon_swarm_e2e_tests PRIVATE
        FALCON_SWARMD_BIN="$<TARGET_FILE:falcon-swarmd>"
        FALCON_SWARM_RELAY_PEER_BIN="$<TARGET_FILE:falcon-swarm-relay-peer>"
    )

    gtest_discover_tests(falcon_swarm_e2e_tests
        DISCOVERY_TIMEOUT 30
    )
endif()
