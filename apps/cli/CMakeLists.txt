cmake_minimum_required(VERSION 3.15)

include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/FalconVersion.cmake)

project(falcon-cli
    VERSION ${FALCON_PROJECT_VERSION}
    DESCRIPTION "Falcon command-line download tool"
    LANGUAGES CXX
)

# ============================================================================
# Executable
# ============================================================================

add_executable(falcon-cli
    src/arg_parser.cpp
    src/main.cpp
    src/cli_summary.cpp
    src/config_loader.cpp
)

target_include_directories(falcon-cli PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src)

target_link_libraries(falcon-cli
    PRIVATE
        Falcon::download
        Falcon::core
        Falcon::protocols
)

# P2SP 单发公告复用客户端（ARCH-026）：显式声明依赖与能力宏，
# 关闭 swarm / 缺 CURL 时 main.cpp 走 #else WARN 形态（无隐式链接）
if(TARGET falcon_swarm_client)
    target_link_libraries(falcon-cli PRIVATE falcon_swarm_client)
    target_compile_definitions(falcon-cli PRIVATE FALCON_HAS_SWARM=1)
endif()

# Link nlohmann_json if available
find_package(nlohmann_json QUIET)
if(nlohmann_json_FOUND)
    target_link_libraries(falcon-cli PRIVATE nlohmann_json::nlohmann_json)
    target_compile_definitions(falcon-cli PRIVATE FALCON_USE_JSON)
endif()

target_compile_features(falcon-cli PRIVATE cxx_std_17)

# 版本号单一事实源 = project(VERSION)；CLI 内不得再硬编码版本字符串
target_compile_definitions(falcon-cli PRIVATE
    FALCON_CLI_VERSION="${PROJECT_VERSION}"
)

# ============================================================================
# Optional dependencies
# ============================================================================

# Optional: spdlog for logging
find_package(spdlog QUIET)
if(spdlog_FOUND)
    target_link_libraries(falcon-cli PRIVATE spdlog::spdlog)
endif()

# ============================================================================
# Installation
# ============================================================================

include(GNUInstallDirs)

install(TARGETS falcon-cli
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)

# ============================================================================
# Tests
# ============================================================================

if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
