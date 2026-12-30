# CMakeLists.txt for libfalcon-drives Tests
cmake_minimum_required(VERSION 3.15)

project(falcon_drives_tests_project
    VERSION 0.1.0
    DESCRIPTION "Falcon drives library tests"
    LANGUAGES CXX
)

# ============================================================================
# Find GoogleTest
# ============================================================================
find_package(GTest QUIET)

if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping libfalcon-drives tests")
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
    )
endfunction()

# ============================================================================
# Drives unit tests
# ============================================================================
set(FALCON_DRIVES_TEST_SOURCES)

if(FALCON_ENABLE_CLOUD_STORAGE)
    list(APPEND FALCON_DRIVES_TEST_SOURCES
        unit/cloud_storage_test.cpp
        unit/cloud_storage_coverage_test.cpp
        unit/cloud_storage_coverage_test_part2.cpp
        unit/cloud_storage_provider_test.cpp
    )
endif()

if(FALCON_ENABLE_RESOURCE_SEARCH)
    list(APPEND FALCON_DRIVES_TEST_SOURCES
        unit/search_basic_test.cpp
        unit/resource_search_test.cpp
        unit/resource_search_coverage_test.cpp
        unit/resource_search_coverage_test_part2.cpp
        unit/resource_search_deadline_test.cpp
    )
endif()

if(FALCON_ENABLE_CONFIG_MANAGER)
    list(APPEND FALCON_DRIVES_TEST_SOURCES
        unit/config_manager_test.cpp
        unit/config_manager_test_part2.cpp
    )
endif()

if(FALCON_DRIVES_TEST_SOURCES)
    add_executable(falcon_drives_tests
        ${FALCON_DRIVES_TEST_SOURCES}
        unit/abi_host_setup.cpp
        unit/drives_isolation_test.cpp
        unit/market_manifest_test.cpp
        unit/market_updater_test.cpp
        unit/market_index_test.cpp
        unit/market_permissions_test.cpp
    )

    target_link_libraries(falcon_drives_tests
        PRIVATE
            falcon_core
            falcon_drives
            falcon_protocols
            GTest::gtest_main
    )

    # 门面已不链接第三方库；测试自身直接使用这些头文件/API，显式补齐。
    find_package(nlohmann_json QUIET)
    if(nlohmann_json_FOUND)
        target_link_libraries(falcon_drives_tests PRIVATE nlohmann_json::nlohmann_json)
    endif()

    if(FALCON_ENABLE_CONFIG_MANAGER)
        find_package(SQLite3 REQUIRED)
        find_package(OpenSSL REQUIRED)
        target_include_directories(falcon_drives_tests PRIVATE ${SQLite3_INCLUDE_DIRS})
        if(TARGET SQLite::SQLite3)
            target_link_libraries(falcon_drives_tests PRIVATE SQLite::SQLite3)
        elseif(TARGET SQLite3::SQLite3)
            target_link_libraries(falcon_drives_tests PRIVATE SQLite3::SQLite3)
        else()
            target_link_libraries(falcon_drives_tests PRIVATE ${SQLite3_LIBRARIES})
        endif()
        target_link_libraries(falcon_drives_tests PRIVATE OpenSSL::Crypto OpenSSL::SSL)
    endif()

    add_test_compile_options(falcon_drives_tests)
    add_test_includes(falcon_drives_tests)

    include(GoogleTest)
    # 驱动插件在构建树的位置随套件注入（PluginLoader 只搜 exe 旁/安装前缀；
    # 测试二进制在 bin/ 下找不到构建树 falcon/plugins 的 .so，加载失败会让
    # 所有依赖插件的用例报 load_config=false）
    # 多配置生成器（Visual Studio / Ninja ClangCL 等 MSBuild 族）把 DLL 落在
    # per-config 子目录 falcon/plugins/<Config>/ 下——固定路径会让 Windows
    # 构建的 loader 目录为空，ConfigManagerTest 全家桶 1ms 内 initialize=false
    # 全灭（run 46752783646 实证）。注意 $<TARGET_FILE_DIR:...> 在
    # gtest_discover_tests 的 POST_BUILD 语境被**提前展开且丢失 per-config
    # 后缀**（本地 Ninja Multi-Config 复现：生成的 [1]_tests.cmake 里是
    # .../falcon/plugins，插件实际在 .../falcon/plugins/Release，run
    # 46878443880 Windows 全灭同因）——多配置必须用 $<CONFIG> 由 ctest 按
    # -C 配置运行期求值；插件 target 可能被开关裁掉（drives 测试面有
    # gtest_skip 兜底），缺席时回退构建树静态路径。
    # 多配置生成器（Visual Studio 等 MSBuild 族）把 DLL 落在 per-config
    # 子目录 falcon/plugins/<Config>/ 下。genex 注入 ENVIRONMENT 在
    # gtest_discover_tests 里全线不可用：POST_BUILD 模式构建期求值，
    # PRE_TEST 模式同样按构建期快照展开——$<CONFIG> 求成空串、
    # $<TARGET_FILE_DIR:...> 丢 per-config 后缀（本地 Ninja Multi-Config
    # 双实证），FALCON_PLUGIN_DIR 指到无配置父目录、插件加载失败、
    # ConfigManagerTest 全家桶 1ms 内 initialize=false（run 45927741018
    # 起的 Windows 全灭）。结构性兜底：插件 target 在多配置下 POST_BUILD
    # 额外平铺一份到无配置父目录（见 plugins/drives/*/CMakeLists.txt），
    # 这里固定用无 genex 的静态路径，任何生成器/配置组合都成立。
    set(FALCON_PLUGIN_DIR_FOR_TESTS "${CMAKE_BINARY_DIR}/falcon/plugins")
    gtest_discover_tests(falcon_drives_tests
        PROPERTIES ENVIRONMENT
                   "FALCON_PLUGIN_DIR=${FALCON_PLUGIN_DIR_FOR_TESTS}")

    # PLUGCAT-005: isolated lifecycle protection tests without plugin DLL loading.
    add_executable(falcon_plugin_lifecycle_tests
        unit/plugin_lifecycle_guard_test.cpp
    )
    target_link_libraries(falcon_plugin_lifecycle_tests
        PRIVATE falcon_drives GTest::gtest_main
    )
    target_compile_features(falcon_plugin_lifecycle_tests PRIVATE cxx_std_17)
    add_test_compile_options(falcon_plugin_lifecycle_tests)
    add_test_includes(falcon_plugin_lifecycle_tests)
    gtest_discover_tests(falcon_plugin_lifecycle_tests
        PROPERTIES LABELS PLUGCAT-005)

    # PLUGCAT-003: independent signed catalog release updater tests.
    add_executable(falcon_catalog_install_tests
        unit/catalog_release_installer_test.cpp
    )
    target_link_libraries(falcon_catalog_install_tests
        PRIVATE falcon_drives GTest::gtest_main
    )
    target_compile_features(falcon_catalog_install_tests PRIVATE cxx_std_17)
    add_test_compile_options(falcon_catalog_install_tests)
    add_test_includes(falcon_catalog_install_tests)
    gtest_discover_tests(falcon_catalog_install_tests
        PROPERTIES LABELS PLUGCAT-003)
endif()
