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
# CMAKE_MODULE_PATH: DrogonConfig appends its own module dir before loading
# its dependencies, and a config-mode miss writes a redirect for that
# dependency; any later load of DrogonConfig then redirects into our
# Find<Dep> -- which must exist, or the package silently turns "not found"
# (macOS build leg, run 48678917784). This dir carries FindDrogon and a
# Findsqlite3 stub; falcon's cmake/ carries FindLibArchive.
#
# A genuine sqlite3 miss still lets Drogon fail on its own terms later:
# Drogon's headers reference sqlite3.h unconditionally in SQLITE3_ON builds.

include(FindPackageHandleStandardArgs)

set(_FalconFindDrogon_saved_dir "")
if(DEFINED CMAKE_FIND_PACKAGE_REDIRECTS_DIR)
    set(_FalconFindDrogon_saved_dir ${CMAKE_FIND_PACKAGE_REDIRECTS_DIR})
endif()
# Fixed name (no random tag): find_dependency recurses into requests for
# SQLite3, and a find that first met the stub in one redirects dir must
# find the same module on every later request or find_package aborts with
# "_CMAKE_SQLite3_..._FOUND not fulfilled" (macOS leg, run 48674622957).
set(_FalconFindDrogon_stub
    ${CMAKE_BINARY_DIR}/CMakeFiles/falcon-sqlite3-stub)
file(WRITE ${_FalconFindDrogon_stub}/FindSQLite3.cmake
     "# Falcon no-op stub: Drogon's sqlite3 dependency is unused.\n"
     "set(SQLite3_FOUND FALSE)\n")
set(CMAKE_FIND_PACKAGE_REDIRECTS_DIR ${_FalconFindDrogon_stub})

list(APPEND CMAKE_MODULE_PATH
     ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_SOURCE_DIR}/cmake)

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

# Gating is by Drogon_FOUND only: callers pass QUIET without REQUIRED and
# skip their targets themselves when the config is absent.
if(NOT Drogon_FOUND)
    if(Drogon_FIND_REQUIRED)
        message(FATAL_ERROR
            "Drogon not found: install it (apt libdrogon-dev, source "
            "prefix, or vcpkg drogon) and put its cmake dir on "
            "CMAKE_PREFIX_PATH")
    elseif(NOT Drogon_FIND_QUIETLY)
        message(STATUS "Drogon not found; falcon-accountd features disabled")
    endif()
else()
    find_package_handle_standard_args(Drogon
        REQUIRED_VARS Drogon_DIR
        VERSION_VAR Drogon_VERSION)
endif()

unset(_FalconFindDrogon_stub)
unset(_FalconFindDrogon_saved_dir)
