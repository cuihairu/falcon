# CMakeLists.txt for libfalcon-storage Tests
cmake_minimum_required(VERSION 3.15)

project(falcon_storage_tests_project
    VERSION 0.1.0
    DESCRIPTION "Falcon storage library tests"
    LANGUAGES CXX
)

# ============================================================================
# Find GoogleTest
# ============================================================================
find_package(GTest QUIET)

if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping libfalcon-storage tests")
    return()
endif()

enable_testing()

# ============================================================================
# Helper functions
# ============================================================================
function(add_test_compile_options target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_17)

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target_name} PRIVATE
            -Wall -Wextra -Wpedantic -Wno-unused-parameter
            $<$<CONFIG:Debug>:-g -O0>
            $<$<CONFIG:Release>:-O2>
        )
    endif()
endfunction()

function(add_test_includes target_name)
    target_include_directories(${target_name}
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/../src
            ${CMAKE_CURRENT_SOURCE_DIR}/..
            ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/webdav
            ${CMAKE_CURRENT_SOURCE_DIR}/../plugins/s3
    )
endfunction()

# ============================================================================
# Storage unit tests
# ============================================================================
if(FALCON_ENABLE_RESOURCE_BROWSER)
    find_package(OpenSSL QUIET)

    add_executable(falcon_storage_tests
        unit/resource_browser_utils_test.cpp
        unit/resource_browsers_test.cpp
        unit/resource_browser_edges_test.cpp
        unit/xml_scan_coverage_test.cpp
        unit/webdav_browser_mock_test.cpp
        unit/storage_presets_test.cpp
        unit/storage_isolation_test.cpp
    )
    if(FALCON_ENABLE_STORAGE_S3)
        target_sources(falcon_storage_tests PRIVATE unit/s3_browser_mock_test.cpp)
    endif()
    # mock_ftp_server.hpp POSIX-only（netinet/in.h 等零 _WIN32 适配）——
    # FTP mock 测试仅 POSIX 平台编入
    if(NOT WIN32)
        target_sources(falcon_storage_tests PRIVATE unit/ftp_browser_mock_test.cpp)
    endif()
    # sftp_browser_sshd_test POSIX-only（自托管 sshd 夹具形态同 protocols
    # sftp_sshd_integration_test：系统无 sshd/sftp-server 时 GTEST_SKIP）
    if(NOT WIN32 AND FALCON_ENABLE_STORAGE_SFTP)
        target_sources(falcon_storage_tests
            PRIVATE unit/sftp_browser_sshd_test.cpp)
    endif()
    # smb_browser_test POSIX-only（解析/工厂面 + 外部 samba 容器走查：
    # FALCON_SMB_TEST_URL 缺失时 GTEST_SKIP，见测试文件头 docker 配方）
    if(NOT WIN32 AND FALCON_ENABLE_STORAGE_SMB)
        target_sources(falcon_storage_tests
            PRIVATE unit/smb_browser_test.cpp)
    endif()

    target_link_libraries(falcon_storage_tests
        PRIVATE
            falcon_core
            falcon_storage
            GTest::gtest_main
    )

    # per-provider 宏与库侧同值（§5.2：provider option 维度透传给测试
    # TU；OpenSSL 维度由下方与库同款的 OPENSSL_FOUND 条件承载，
    # FALCON_ENABLE_CRYPTO_STORAGE_BROWSERS 保持对测试 TU 不可见）
    foreach(_provider S3 OSS COS KODO UPYUN SFTP SMB)
        if(FALCON_ENABLE_STORAGE_${_provider})
            target_compile_definitions(falcon_storage_tests
                PRIVATE FALCON_ENABLE_STORAGE_${_provider})
        endif()
    endforeach()

    if(OPENSSL_FOUND AND TARGET OpenSSL::Crypto)
        if(FALCON_ENABLE_STORAGE_S3)
            target_sources(falcon_storage_tests PRIVATE unit/s3_browser_auth_test.cpp)
        endif()
        if(FALCON_ENABLE_STORAGE_OSS)
            target_sources(falcon_storage_tests PRIVATE unit/oss_browser_mock_test.cpp)
        endif()
        if(FALCON_ENABLE_STORAGE_COS)
            target_sources(falcon_storage_tests PRIVATE unit/cos_browser_mock_test.cpp)
        endif()
        if(FALCON_ENABLE_STORAGE_KODO)
            target_sources(falcon_storage_tests PRIVATE unit/kodo_browser_mock_test.cpp)
        endif()
        if(FALCON_ENABLE_STORAGE_UPYUN)
            target_sources(falcon_storage_tests PRIVATE unit/upyun_browser_mock_test.cpp)
        endif()
        if(FALCON_ENABLE_STORAGE_OSS
                OR FALCON_ENABLE_STORAGE_COS
                OR FALCON_ENABLE_STORAGE_KODO
                OR FALCON_ENABLE_STORAGE_UPYUN)
            target_sources(falcon_storage_tests PRIVATE unit/resource_cloud_browsers_test.cpp)
        endif()
        if(FALCON_ENABLE_STORAGE_S3
                OR FALCON_ENABLE_STORAGE_OSS
                OR FALCON_ENABLE_STORAGE_COS
                OR FALCON_ENABLE_STORAGE_KODO
                OR FALCON_ENABLE_STORAGE_UPYUN)
            target_sources(falcon_storage_tests PRIVATE unit/storage_injection_test.cpp)
        endif()
    endif()

    add_test_compile_options(falcon_storage_tests)
    add_test_includes(falcon_storage_tests)

    include(GoogleTest)
    # SmbBrowserSambaTest 共用同一 samba 共享根（单服务器单 share，夹具路径
    # 无法按用例隔离）：并发兄弟进程在根目录建 /fops 会让「根目录精确集」
    # 断言偶发假红（全量 -j4 下实爆一次）→ RESOURCE_LOCK 串行化该 suite。
    # TEST_FILTER/PROPERTIES 需 CMake 3.18+，旧版回落单路发现（无锁）。
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.18)
        gtest_discover_tests(falcon_storage_tests
            TEST_FILTER "SmbBrowserSambaTest.*"
            PROPERTIES RESOURCE_LOCK "falcon_samba_share")
        gtest_discover_tests(falcon_storage_tests
            TEST_FILTER "*-SmbBrowserSambaTest.*")
    else()
        gtest_discover_tests(falcon_storage_tests)
    endif()
endif()
