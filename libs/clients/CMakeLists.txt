cmake_minimum_required(VERSION 3.15)

# ============================================================================
# 跨应用复用客户端库（ARCH-026）
#
# falcon_account_device_client 与 falcon_swarm_client 被 daemon / CLI / 服务
# 测试共同消费。目标在此独立声明并早于所有 apps/ 子目录添加，消费端在自身
# CMakeLists 中显式 link + 定义能力宏；根构建脚本不再事后补链，避免依赖
# 目录处理顺序和可选目标的隐式耦合。
#
# 源码仍留在 apps/accountd 与 apps/swarmd 中，通过显式路径引用；服务本体
# （Drogon / rendezvous / 可执行）仍由各自 apps/ 子目录负责。
# ============================================================================

find_package(OpenSSL QUIET)
find_package(nlohmann_json QUIET)
find_package(CURL QUIET)

set(_falcon_clients_root "${CMAKE_CURRENT_SOURCE_DIR}/../..")

# ---- 账号设备验签与 lookup 客户端（仅需 OpenSSL / CURL / nlohmann_json） ----
# 账号服务关闭时不构造客户端目标，消费端因此不会隐式链接或得到能力宏。
if(FALCON_BUILD_ACCOUNTD AND TARGET OpenSSL::Crypto AND nlohmann_json_FOUND
        AND TARGET CURL::libcurl)
    add_library(falcon_account_device_client STATIC
        ${_falcon_clients_root}/apps/accountd/src/device_attestation_verifier.cpp
        ${_falcon_clients_root}/apps/accountd/src/device_attestation_http.cpp
        ${_falcon_clients_root}/apps/accountd/src/device_claim_wire.cpp
        ${_falcon_clients_root}/apps/accountd/src/device_claim_verifier.cpp
        ${_falcon_clients_root}/apps/accountd/src/attested_device.cpp
        ${_falcon_clients_root}/apps/accountd/src/crypto_util.cpp
        ${_falcon_clients_root}/apps/accountd/src/jwt.cpp
    )
    add_library(Falcon::account_client ALIAS falcon_account_device_client)
    target_compile_features(falcon_account_device_client PUBLIC cxx_std_17)
    target_include_directories(falcon_account_device_client PUBLIC
        ${_falcon_clients_root}/apps/accountd/src
        ${_falcon_clients_root}/apps/accountd/include
    )
    target_link_libraries(falcon_account_device_client
        PUBLIC OpenSSL::Crypto nlohmann_json::nlohmann_json CURL::libcurl
    )
endif()

# ---- Swarm 线协议公共层 + 节点侧客户端 ----
# 依赖 daemon 包拆出的 falcon_ws_protocol / falcon_daemon_core；仅在 swarm
# 服务开启时构造，缺任一依赖或缺 CURL 时优雅跳过，消费端按 TARGET 决定链接。
if(FALCON_BUILD_SWARMD AND TARGET falcon_ws_protocol AND TARGET falcon_daemon_core
        AND TARGET OpenSSL::Crypto AND nlohmann_json_FOUND)
    add_library(falcon_swarm_common STATIC
        ${_falcon_clients_root}/apps/swarmd/src/common/swarm_crypto.cpp
        ${_falcon_clients_root}/apps/swarmd/src/common/swarm_crypto.hpp
        ${_falcon_clients_root}/apps/swarmd/src/common/swarm_protocol.cpp
        ${_falcon_clients_root}/apps/swarmd/src/common/swarm_protocol.hpp
        ${_falcon_clients_root}/apps/swarmd/src/common/swarm_relay_proto.cpp
        ${_falcon_clients_root}/apps/swarmd/src/common/swarm_relay_proto.hpp
    )
    target_link_libraries(falcon_swarm_common
        PUBLIC Falcon::core nlohmann_json::nlohmann_json OpenSSL::Crypto
    )
    # NOMINMAX：windows.h 的 min/max 宏污染 std::min/std::max/numeric_limits
    target_compile_definitions(falcon_swarm_common PUBLIC NOMINMAX)
    target_include_directories(falcon_swarm_common
        PUBLIC ${_falcon_clients_root}/apps/swarmd/src
    )
    target_compile_features(falcon_swarm_common PRIVATE cxx_std_17)

    if(TARGET CURL::libcurl)
        add_library(falcon_swarm_client STATIC
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_client.cpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_client.hpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_http_client.cpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_http_client.hpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_key_store.cpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_key_store.hpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_ws_subscriber.cpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_ws_subscriber.hpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_relay_client.cpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_relay_client.hpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_device_channel.cpp
            ${_falcon_clients_root}/apps/swarmd/src/client/swarm_device_channel.hpp
        )
        add_library(Falcon::swarm_client ALIAS falcon_swarm_client)
        target_link_libraries(falcon_swarm_client
            PUBLIC falcon_swarm_common
            PRIVATE falcon_ws_protocol CURL::libcurl
        )
        target_compile_features(falcon_swarm_client PRIVATE cxx_std_17)
    endif()
endif()
