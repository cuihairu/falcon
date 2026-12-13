cmake_minimum_required(VERSION 3.15)

# ============================================================================
# falcon-accountd：账号服务（docs/design/account-service.md，ACC-SRV-000）
#
# 自足包：只依赖 Drogon（HTTP/ORM）、OpenSSL（JWT 签发 §1 A4）、
# nlohmann_json（JSON 全链 §1 A3）。不依赖 daemon/core 包。
#
# 守卫链：缺 Drogon 时整包优雅跳过（形态同 apps/swarmd 守卫链）。
# 守卫只保护未装依赖的本地环境；CI 必须真编本目标（§6 M0：
# Ubuntu 源码前缀安装 / Windows·macOS vcpkg manifest）。
# ============================================================================

# DrogonConfig's find_dependency(SQLite3) is defused in the included file
# (find_dependency memo, see its header); /usr/local for the macOS source
# prefix.
list(APPEND CMAKE_PREFIX_PATH /usr/local)
include(${CMAKE_SOURCE_DIR}/cmake/FalconFindPackageDrogon.cmake)
if(NOT Drogon_FOUND)
    message(WARNING
        "Drogon not found: falcon-accountd targets will be skipped "
        "(account service requires Drogon: apt libdrogon-dev, source "
        "prefix, or vcpkg drogon)")
    return()
endif()

find_package(OpenSSL QUIET)
if(NOT TARGET OpenSSL::Crypto)
    message(WARNING
        "OpenSSL not found: falcon-accountd targets will be skipped "
        "(JWT signing requires OpenSSL EVP)")
    return()
endif()

find_package(nlohmann_json QUIET)
if(NOT nlohmann_json_FOUND)
    message(WARNING
        "nlohmann_json not found: falcon-accountd targets will be skipped")
    return()
endif()

# 邮件通道（A5）：libcurl SMTP
find_package(CURL QUIET)
if(NOT TARGET CURL::libcurl)
    message(WARNING
        "libcurl not found: falcon-accountd targets will be skipped "
        "(mail sender requires CURL::libcurl)")
    return()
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
if(WIN32)
    # The vcpkg Drogon import target in Visual Studio's generator omits its
    # Trantor and Winsock import libraries from the generated link closure.
    # Keep accountd's public link interface complete for the daemon and tests.
    target_link_libraries(falcon_account_core PUBLIC Trantor::Trantor ws2_32)
endif()

add_executable(falcon-accountd src/main.cpp)
target_compile_features(falcon-accountd PRIVATE cxx_std_17)
target_link_libraries(falcon-accountd PRIVATE falcon_account_core)

include(GNUInstallDirs)

install(TARGETS falcon-accountd
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# ACC-SRV-007 §6 M0: emit a build-root stamp only when the guard chain above
# actually fell through (all deps present, targets added). A skip leaves NO
# stamp — CI greps this file to prove accountd was really configured/built on
# every matrix leg instead of being silently swallowed by an early return().
# Generator-agnostic (always at ${CMAKE_BINARY_DIR}) unlike the per-target
# CMakeFiles/*.dir layout, which differs between Ninja/MSBuild/Makefile.
file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/falcon_accountd_configured.stamp"
     CONTENT "falcon-accountd falcon_account_core configured+built\n")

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

# Tests（GTest 在位才编；与 daemon/swarmd 包同守卫形制）
if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
