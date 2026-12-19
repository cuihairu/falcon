cmake_minimum_required(VERSION 3.15)

# Shared dependencies for device verification and the Linux account service.
find_package(OpenSSL QUIET)
if(NOT TARGET OpenSSL::Crypto)
    message(WARNING
        "OpenSSL not found: account targets will be skipped "
        "(JWT signing requires OpenSSL EVP)")
    return()
endif()

find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    message(WARNING
        "nlohmann_json not found: account targets will be skipped")
    return()
endif()

find_package(CURL QUIET)
if(NOT TARGET CURL::libcurl)
    message(WARNING
        "libcurl not found: account targets will be skipped "
        "(account HTTP client requires CURL::libcurl)")
    return()
endif()

# daemon 强身份门的生产装配（ACC-SRV-006）：本地验签 + lookup 客户端只依赖
# libcurl/OpenSSL/nlohmann，不链 Drogon——falcon-daemon 事后直接链它，
# 不被拖进账号服务框架
add_library(falcon_account_device_client STATIC
    src/device_attestation_verifier.cpp
    src/device_attestation_http.cpp
    src/device_claim_wire.cpp
    src/device_claim_verifier.cpp
    src/attested_device.cpp
    src/crypto_util.cpp
    src/jwt.cpp
)
target_compile_features(falcon_account_device_client PUBLIC cxx_std_17)
target_include_directories(falcon_account_device_client PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(falcon_account_device_client
    PUBLIC OpenSSL::Crypto nlohmann_json::nlohmann_json CURL::libcurl
)

if(NOT FALCON_BUILD_ACCOUNTD)
    return()
endif()

include(${CMAKE_SOURCE_DIR}/cmake/FalconFindPackageDrogon.cmake)
if(NOT Drogon_FOUND)
    message(FATAL_ERROR "FALCON_BUILD_ACCOUNTD requires Drogon with SQLite support")
endif()

# Drogon::Drogon may be an imported INTERFACE target whose include dir is
# not a system dir: compile one include-only TU first, so a wrong include dir
# fails here even when the rest of the package is not built.
set(CMAKE_CXX_STANDARD 17)
add_library(falcon_account_drogon_probe OBJECT header_probe.cpp)
target_compile_features(falcon_account_drogon_probe PRIVATE cxx_std_17)
target_link_libraries(falcon_account_drogon_probe PRIVATE Drogon::Drogon)

message(STATUS "falcon-accountd targets enabled")

add_library(falcon_account_core STATIC
    src/health_controller.cpp
    src/crypto_util.cpp
    src/falcon_id.cpp
    src/clock.cpp
    src/rate_limiter.cpp
    src/jwt.cpp
    src/config.cpp
    src/db.cpp
    src/mail_sender.cpp
    src/http_util.cpp
    src/auth_guard.cpp
    src/service_context.cpp
    src/challenge_store.cpp
    src/auth_controller.cpp
    src/session_controller.cpp
    src/profile_controller.cpp
    src/device_controller.cpp
    src/email_change_controller.cpp
    src/friend_controller.cpp
    src/share_group_controller.cpp
    src/attested_device.cpp
)
target_compile_features(falcon_account_core PUBLIC cxx_std_17)
target_include_directories(falcon_account_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(falcon_account_core
    PUBLIC Drogon::Drogon OpenSSL::Crypto nlohmann_json::nlohmann_json
           CURL::libcurl
)
add_executable(falcon-accountd src/main.cpp)
target_compile_features(falcon-accountd PRIVATE cxx_std_17)
target_link_libraries(falcon-accountd PRIVATE falcon_account_core)

include(GNUInstallDirs)

install(TARGETS falcon-accountd
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# Linux CI checks that the server target was configured.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/falcon_accountd_configured.stamp"
     CONTENT "falcon-accountd falcon_account_core configured+built\n")

# Tests（GTest 在位才编；与 daemon/swarmd 包同守卫形制）
if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
