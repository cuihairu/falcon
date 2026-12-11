# FalconFindPackageDrogon.cmake — Drogon via its config, sqlite3 dependency
# defused (include this, do NOT call find_package(Drogon) directly).
#
# DrogonConfig.cmake from a BUILD_SQLITE3=ON build lists
# `find_dependency(SQLite3)` unconditionally (upstream v1.9.11 and the apt
# / vcpkg configs alike). falcon never uses the sqlite3 ORM (apps/accountd
# opens its DB itself), so a config-mode sqlite3 probe miss must not kill
# configure on legs whose paths differ from the drogon build step (macOS
# build leg, run 48678917784).
#
# How the dependency is defused: CMakeFindDependencyMacro memoizes the
# result of each find_dependency call in `_CMAKE_<dep>_<sha256>_FOUND`
# (hash of "SQLite3;;0" for a bare requires=0 call). While DrogonConfig
# loads, the memo for SQLite3 is TRUE and the real request is answered by
# the no-op stub below, so the dependency never probes for sqlite3. No
# redirect stub, no CMAKE_FIND_PACKAGE_REDIRECTS_DIR override: CMake 4.2
# keeps its own value for that read-only variable, so a stub written
# elsewhere was never loaded.
#
# The memo lives in the config's include scope (CMake >= 4.2) or one scope
# up (CMake 3.30..4.1); it is set at both. The previous value and the
# include() are restored right after, so a later find_package(SQLite3) in
# the project (plugins/drives/config_storage) or another package's
# find_dependency(SQLite3) still performs a real, target-creating probe.
# Older CMake ignores the memo, so the stub must not leak outside this call.
#
# CMAKE_MODULE_PATH: DrogonConfig appends its own module dir before loading
# its dependencies; any config-mode miss writes a redirect for that
# dependency, and a later load of DrogonConfig then redirects into our
# Find<Dep> -- which must exist, or the package silently turns "not found"
# (macOS build leg, run 48678917784). This dir carries FindDrogon and a
# Findsqlite3 stub; falcon's cmake/ carries FindLibArchive.

include(FindPackageHandleStandardArgs)

string(SHA256 _FalconFindDrogon_sqlite_hash "SQLite3;;0")
set(_FalconFindDrogon_sqlite_memo
    _CMAKE_SQLite3_${_FalconFindDrogon_sqlite_hash}_FOUND)
if(DEFINED ${_FalconFindDrogon_sqlite_memo})
    set(_FalconFindDrogon_sqlite_saved ${${_FalconFindDrogon_sqlite_memo}})
    set(_FalconFindDrogon_sqlite_had TRUE)
else()
    set(_FalconFindDrogon_sqlite_had FALSE)
endif()
set(${_FalconFindDrogon_sqlite_memo} TRUE)
set(${_FalconFindDrogon_sqlite_memo} TRUE PARENT_SCOPE)

set(_FalconFindDrogon_stub
    ${CMAKE_BINARY_DIR}/CMakeFiles/falcon-sqlite3-stub)
file(WRITE ${_FalconFindDrogon_stub}/FindSQLite3.cmake
     "# Falcon no-op stub: Drogon's sqlite3 dependency is unused.\n"
     "set(SQLite3_FOUND TRUE)\n")
include(${_FalconFindDrogon_stub}/FindSQLite3.cmake)
list(APPEND CMAKE_MODULE_PATH
     ${CMAKE_CURRENT_LIST_DIR} ${CMAKE_SOURCE_DIR}/cmake)

if(NOT Drogon_FIND_VERSION)
    find_package(Drogon CONFIG QUIET)
else()
    find_package(Drogon ${Drogon_FIND_VERSION} CONFIG QUIET)
endif()

if(_FalconFindDrogon_sqlite_had)
    set(${_FalconFindDrogon_sqlite_memo} ${_FalconFindDrogon_sqlite_saved})
    set(${_FalconFindDrogon_sqlite_memo} ${_FalconFindDrogon_sqlite_saved}
        PARENT_SCOPE)
else()
    unset(${_FalconFindDrogon_sqlite_memo})
    unset(${_FalconFindDrogon_sqlite_memo} PARENT_SCOPE)
endif()
unset(SQLite3_FOUND)
unset(SQLite3_FOUND PARENT_SCOPE)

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

unset(_FalconFindDrogon_sqlite_hash)
unset(_FalconFindDrogon_sqlite_memo)
unset(_FalconFindDrogon_sqlite_saved)
unset(_FalconFindDrogon_sqlite_had)
unset(_FalconFindDrogon_stub)
