cmake_minimum_required(VERSION 3.15)

# ============================================================================
# falcon-accountd 测试（形制母本：apps/swarmd/tests/CMakeLists.txt）
#
# 进程内 Drogon app（port=0 → getListeners() 读回）+ 裸 socket HTTP，
# 见 accountd_test_harness.hpp 头注。
# ============================================================================

find_package(GTest QUIET)
if(NOT GTest_FOUND)
    message(WARNING "GTest not found: falcon-accountd tests will be skipped")
    return()
endif()

find_package(Threads REQUIRED)

include(GoogleTest)
enable_testing()

add_executable(falcon_accountd_tests
    account_health_test.cpp
    account_jwt_test.cpp
    account_auth_test.cpp
    account_device_profile_test.cpp
    account_friend_test.cpp
    account_group_test.cpp
    account_attested_device_test.cpp
    account_device_claim_test.cpp
    account_device_attestation_http_test.cpp
)
target_compile_features(falcon_accountd_tests PRIVATE cxx_std_17)
target_link_libraries(falcon_accountd_tests
    PRIVATE falcon_account_core falcon_account_device_client
            GTest::gtest GTest::gtest_main Threads::Threads
)
target_include_directories(falcon_accountd_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

gtest_discover_tests(falcon_accountd_tests DISCOVERY_TIMEOUT 30)
