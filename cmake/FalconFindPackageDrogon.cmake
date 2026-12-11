# FalconFindPackageDrogon.cmake — Drogon for falcon-accountd, sqlite3
# dependency defused (include this, do NOT call find_package(Drogon)).
#
# Route 1: the package config (DrogonConfig.cmake). CMakeFindDependencyMacro
#   memoizes each find_dependency result in `_CMAKE_<dep>_<sha256>_FOUND`
#   (hash of "SQLite3;;0" for a bare requires=0 call). While the config
#   loads, the memo for SQLite3 is TRUE and the real request is answered by
#   a no-op stub, so the sqlite3 dependency never probes (on CMake 4.2 the
#   config's FindSQLite3 resolves to the deprecated SQLite::SQLite3 target;
#   the memo also makes its request inert). The previous memo and
#   SQLite3_FOUND are restored right after, so a later
#   find_package(SQLite3) in the project (plugins/drives/config_storage)
#   still performs a real, target-creating probe.
# Route 2: cmake/FindDrogon.cmake (include dir + library, Gnu type), when
#   no config was found. Which runner CMake aborts on DrogonConfig's
#   REQUIRED find_dependency chain (Jsoncpp/Trantor/ZLIB/UUID...) differs
#   by version and is not yet confirmed; the fallback keeps accountd
#   buildable there, and the callers' header probe + link/test prove the
#   headers and libdrogon are usable.
#
# CMAKE_MODULE_PATH note: DrogonConfig appends its own module dir before
# loading its dependencies; any config-mode miss writes a redirect for that
# dependency, and a later load of DrogonConfig then redirects into our
# Find<Dep> -- which must exist, or the package turns "not found" (macOS
# build leg, run 48678917784). This dir carries FindDrogon and a Findsqlite3
# case variant (empty SQLite3_lib, see that file); falcon's cmake/ carries
# FindLibArchive.

set(_FalconFindDrogon_saved_module_path ${CMAKE_MODULE_PATH})
list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_LIST_DIR})

# --- Route 1: config, with the sqlite3 find_dependency memo----------------
# PARENT_SCOPE is invalid in the top-level scope (e.g. a top-level include()).
set(_FalconFindDrogon_toplevel FALSE)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(_FalconFindDrogon_toplevel TRUE)
endif()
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
if(NOT _FalconFindDrogon_toplevel)
    set(${_FalconFindDrogon_sqlite_memo} TRUE PARENT_SCOPE)
endif()

set(_FalconFindDrogon_stub
    ${CMAKE_BINARY_DIR}/CMakeFiles/falcon-sqlite3-stub)
file(WRITE ${_FalconFindDrogon_stub}/FindSQLite3.cmake
     "# Falcon no-op stub: Drogon's sqlite3 dependency is unused.\n"
     "set(SQLite3_FOUND TRUE)\n")
include(${_FalconFindDrogon_stub}/FindSQLite3.cmake)

# DrogonConfig prepends its own dir to CMAKE_MODULE_PATH (it carries a
# LuaDist FindSQLite3 with a broken SQLite3_lib); the SQLite3 request must
# resolve into our proxy instead. Re-prepend right before the call.
list(PREPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_LIST_DIR})
# NOT_FOUND bypasses the redirect dir: a miss from an earlier run (or a
# sibling package's dependency) would otherwise replay this config's own
# chain and fail on first-run-only symbols (project() macros).
set(Drogon_DIR "")
if(NOT Drogon_FIND_VERSION)
    find_package(Drogon CONFIG QUIET)
else()
    find_package(Drogon ${Drogon_FIND_VERSION} CONFIG QUIET)
endif()

if(_FalconFindDrogon_sqlite_had)
    set(${_FalconFindDrogon_sqlite_memo} ${_FalconFindDrogon_sqlite_saved})
else()
    unset(${_FalconFindDrogon_sqlite_memo})
endif()
unset(SQLite3_FOUND)
if(NOT _FalconFindDrogon_toplevel)
    if(_FalconFindDrogon_sqlite_had)
        set(${_FalconFindDrogon_sqlite_memo} ${_FalconFindDrogon_sqlite_saved}
            PARENT_SCOPE)
    else()
        unset(${_FalconFindDrogon_sqlite_memo} PARENT_SCOPE)
    endif()
    unset(SQLite3_FOUND PARENT_SCOPE)
endif()

if(Drogon_FOUND AND NOT TARGET Drogon::Drogon)
    message(FATAL_ERROR
        "Drogon config found but Drogon::Drogon is missing (${Drogon_DIR})")
endif()

# --- Route 2: module finder (include dir + library) -----------------------
if(NOT Drogon_FOUND)
    find_package(Drogon MODULE QUIET)
endif()

set(CMAKE_MODULE_PATH ${_FalconFindDrogon_saved_module_path})

# Gating is by Drogon_FOUND only: callers pass QUIET without REQUIRED and
# skip their targets themselves when the package is absent.
if(NOT Drogon_FOUND)
    if(Drogon_FIND_REQUIRED)
        message(FATAL_ERROR
            "Drogon not found: install it (apt libdrogon-dev, source "
            "prefix, or vcpkg drogon) and put its cmake dir on "
            "CMAKE_PREFIX_PATH")
    elseif(NOT Drogon_FIND_QUIETLY)
        message(STATUS "Drogon not found; falcon-accountd features disabled")
    endif()
endif()

unset(_FalconFindDrogon_saved_module_path)
unset(_FalconFindDrogon_toplevel)
unset(_FalconFindDrogon_sqlite_hash)
unset(_FalconFindDrogon_sqlite_memo)
unset(_FalconFindDrogon_sqlite_saved)
unset(_FalconFindDrogon_sqlite_had)
unset(_FalconFindDrogon_stub)
