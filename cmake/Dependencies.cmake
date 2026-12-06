# Falcon Project Dependencies
# ============================================================================
# This file manages all external dependencies for the Falcon project.
# Dependencies are optional where possible to allow minimal builds.
# ============================================================================

# ============================================================================
# Threads (Required)
# ============================================================================
find_package(Threads REQUIRED)

# ============================================================================
# spdlog - Logging (Optional)
# ============================================================================
find_package(spdlog QUIET)
if(spdlog_FOUND)
    message(STATUS "Found spdlog: logging enabled")
else()
    message(STATUS "spdlog not found: using basic logging")
endif()

# ============================================================================
# nlohmann_json - JSON parsing (Optional)
# ============================================================================
find_package(nlohmann_json QUIET)
if(nlohmann_json_FOUND)
    message(STATUS "Found nlohmann_json: JSON config enabled")
else()
    message(STATUS "nlohmann_json not found: JSON config disabled")
endif()

# ============================================================================
# libcurl - HTTP/FTP support (Optional, for plugins)
# ============================================================================
if(FALCON_ENABLE_HTTP OR FALCON_ENABLE_FTP)
    find_package(CURL QUIET)
    if(CURL_FOUND)
        message(STATUS "Found libcurl: HTTP/FTP plugins enabled")
    else()
        message(STATUS "libcurl not found: HTTP/FTP plugins will have limited functionality")
    endif()
endif()

# OpenSSL - TLS/SSL support (Optional, for HTTPS)
# ============================================================================
find_package(OpenSSL QUIET)
if(OpenSSL_FOUND)
    message(STATUS "Found OpenSSL: TLS support enabled")
else()
    message(STATUS "OpenSSL not found: TLS support disabled")
endif()

# ============================================================================
# libtorrent-rasterbar - BitTorrent support (Optional)
# ============================================================================
if(FALCON_ENABLE_BITTORRENT)
    find_package(LibtorrentRasterbar QUIET)
    if(LibtorrentRasterbar_FOUND)
        message(STATUS "Found libtorrent: BitTorrent plugin enabled")
    else()
        message(WARNING "libtorrent not found: BitTorrent plugin will have limited functionality")
    endif()
endif()

# ============================================================================
# Google Test - Testing framework (Optional)
# ============================================================================
if(FALCON_BUILD_TESTS)
    if(NOT GTest_DIR AND EXISTS "/usr/local/lib/cmake/GTest")
        list(APPEND CMAKE_PREFIX_PATH "/usr/local")
    endif()

    if(NOT GTest_DIR AND EXISTS "/opt/homebrew/lib/cmake/GTest")
        list(APPEND CMAKE_PREFIX_PATH "/opt/homebrew")
    endif()

    find_package(GTest QUIET)
    if(GTest_FOUND)
        include(GoogleTest)
        message(STATUS "Found GTest: tests enabled")
    else()
        message(STATUS "GTest not found: test targets that require it will be skipped")
    endif()
endif()

# ============================================================================
# Code coverage (Optional)
# ============================================================================
if(FALCON_ENABLE_COVERAGE)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        add_compile_options(--coverage -fprofile-arcs -ftest-coverage)
        add_link_options(--coverage)
        message(STATUS "Code coverage enabled")
    else()
        message(WARNING "Code coverage only supported on GCC/Clang")
    endif()
endif()
