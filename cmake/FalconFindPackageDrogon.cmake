# FalconFindPackageDrogon.cmake — Drogon via its config, sqlite3 dependency
# defused (include this, do NOT call find_package(Drogon) directly).
#
# DrogonConfig.cmake from a BUILD_SQLITE3=ON build lists
# `find_dependency(SQLite3)` (CMake < 3.30 configs carry no
# @SQLite3_FOUND@ guard). falcon never uses the sqlite3 ORM (apps/accountd
# opens its DB itself), so a config-mode sqlite3 probe miss must not kill
# configure on legs whose paths differ from the drogon build step.
#
# Loads the config with CMAKE_FIND_PACKAGE_REDIRECTS_DIR pointed at a no-op
# FindSQLite3 stub, so the dependency resolves there. find_dependency only
# soft-fails on a miss unless the caller itself was REQUIRED.
#
# A genuine sqlite3 miss still lets Drogon fail on its own terms later:
# Drogon's headers reference sqlite3.h unconditionally in SQLITE3_ON builds.

include(FindPackageHandleStandardArgs)

set(_FalconFindDrogon_saved_dir "")
if(DEFINED CMAKE_FIND_PACKAGE_REDIRECTS_DIR)
    set(_FalconFindDrogon_saved_dir ${CMAKE_FIND_PACKAGE_REDIRECTS_DIR})
endif()
string(RANDOM LENGTH 8 _FalconFindDrogon_tag)
set(_FalconFindDrogon_stub
    ${CMAKE_BINARY_DIR}/CMakeTmp/falcon-sqlite3-stub-${_FalconFindDrogon_tag})
file(WRITE ${_FalconFindDrogon_stub}/FindSQLite3.cmake
     "# Falcon no-op stub: Drogon's sqlite3 dependency is unused.\n"
     "set(SQLite3_FOUND FALSE)\n")
set(CMAKE_FIND_PACKAGE_REDIRECTS_DIR ${_FalconFindDrogon_stub})

if(NOT Drogon_FIND_VERSION)
    find_package(Drogon CONFIG QUIET)
else()
    find_package(Drogon ${Drogon_FIND_VERSION} CONFIG QUIET)
endif()

if(_FalconFindDrogon_saved_dir)
    set(CMAKE_FIND_PACKAGE_REDIRECTS_DIR ${_FalconFindDrogon_saved_dir})
else()
    unset(CMAKE_FIND_PACKAGE_REDIRECTS_DIR)
endif()

if(Drogon_FOUND)
    find_package_handle_standard_args(Drogon
        REQUIRED_VARS Drogon_DIR
        VERSION_VAR Drogon_VERSION)
elseif(Drogon_FIND_REQUIRED)
    message(FATAL_ERROR
        "Drogon not found: install it (apt libdrogon-dev, source prefix, "
        "or vcpkg drogon) and put its cmake dir on CMAKE_PREFIX_PATH")
elseif(NOT Drogon_FIND_QUIETLY)
    message(STATUS "Drogon not found; falcon-accountd features disabled")
endif()

unset(_FalconFindDrogon_tag)
unset(_FalconFindDrogon_stub)
unset(_FalconFindDrogon_saved_dir)
