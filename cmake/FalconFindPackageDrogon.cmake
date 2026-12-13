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
#   the config route did not end with Drogon::Drogon defined -- the config
#   aborts on its REQUIRED find_dependency chain (vcpkg: Jsoncpp/Trantor/
#   ZLIB/UUID), or came back before creating its target. The fallback keeps
#   accountd buildable there, and the callers' header probe + link/test
#   prove the headers and drogon library are usable. A Drogon::Drogon the
#   config did create wins over both.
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
# Drogon_DIR must name a directory, not NOT_FOUND: CMake then bypasses the
# redirect dir, where an earlier miss (this run or an older one) replays a
# failing DrogonConfig. The package's config rewrites the variable to its
# own dir in the call's scope. In the top-level scope this set also removes
# every normal variable of this include when the call returns (CMP0126).
if(NOT Drogon_DIR)
    set(Drogon_DIR "-")
endif()
if(NOT Drogon_FIND_VERSION)
    find_package(Drogon CONFIG QUIET)
else()
    find_package(Drogon ${Drogon_FIND_VERSION} CONFIG QUIET)
endif()

# vcpkg's export sets INTERFACE_LINK_LIBRARIES to the BUILD-tree name
# `trantor`, which no installed package defines (the installed target is
# Trantor::Trantor); accountd then compiles but fails to link with ~18
# trantor LNK2001 (run 48974588700). Rename the entry once the target
# exists, and stay quiet without it (the header probe and link tests still
# prove usability; CI's REQUIRED call turns the gap into a Configure error).
if(TARGET Drogon::Drogon)
    get_target_property(_FalconFindDrogon_link
        Drogon::Drogon INTERFACE_LINK_LIBRARIES)
    if(_FalconFindDrogon_link)
        list(FIND _FalconFindDrogon_link "trantor"
            _FalconFindDrogon_bare_trantor)
        if(NOT _FalconFindDrogon_bare_trantor EQUAL -1)
            if(TARGET Trantor::Trantor)
                list(REMOVE_ITEM _FalconFindDrogon_link "trantor")
                list(APPEND _FalconFindDrogon_link Trantor::Trantor)
                set_property(TARGET Drogon::Drogon PROPERTY
                    INTERFACE_LINK_LIBRARIES "${_FalconFindDrogon_link}")
                if(NOT Drogon_FIND_QUIETLY)
                    message(STATUS
                        "drogon export: trantor -> Trantor::Trantor")
                endif()
            elseif(Drogon_FIND_REQUIRED)
                message(FATAL_ERROR
                    "drogon export links bare `trantor` but no "
                    "Trantor::Trantor target exists (the site sets "
                    "CMAKE_PREFIX_PATH; vcpkg CI writes FindTrantor.cmake "
                    "next to DrogonConfig)")
            endif()
        endif()
        unset(_FalconFindDrogon_bare_trantor)
        unset(_FalconFindDrogon_link)
    endif()
    # CI diagnostic for transitive header paths (macOS json/json.h miss).
    if(NOT Drogon_FIND_QUIETLY)
        get_target_property(_FalconFindDrogon_if_link
            Drogon::Drogon INTERFACE_LINK_LIBRARIES)
        message(STATUS "Drogon::Drogon INTERFACE_LINK_LIBRARIES: "
            "${_FalconFindDrogon_if_link}")
        unset(_FalconFindDrogon_if_link)
        if(TARGET Jsoncpp_lib)
            get_target_property(_FalconFindDrogon_json_inc
                Jsoncpp_lib INTERFACE_INCLUDE_DIRECTORIES)
            message(STATUS "Jsoncpp_lib include dirs: "
                "${_FalconFindDrogon_json_inc}")
            unset(_FalconFindDrogon_json_inc)
        else()
            message(STATUS "Jsoncpp_lib target is not defined")
        endif()
    endif()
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

# A config that reports success without its target came back before
# creating it; the module finder below would see Drogon_FOUND and skip.
if(Drogon_FOUND AND NOT TARGET Drogon::Drogon)
    message(FATAL_ERROR
        "Drogon config found but Drogon::Drogon is missing (${Drogon_DIR})")
    unset(Drogon_FOUND)
endif()

# --- Route 2: module finder (include dir + library) -----------------------
# The proxy finds packages relative to CMAKE_MODULE_PATH, which is restored
# below; hand the module where the config was found directly.
if(NOT Drogon_FOUND)
    set(_FalconFindPackageDrogon_pined_dir "${Drogon_DIR}")
    set(_FalconFindPackageDrogon_pinned "-")
    if(_FalconFindPackageDrogon_pined_dir AND
       NOT _FalconFindPackageDrogon_pined_dir STREQUAL "-")
        set(_FalconFindPackageDrogon_pinned
            "${_FalconFindPackageDrogon_pined_dir}")
    endif()
    find_package(Drogon MODULE QUIET)
    unset(_FalconFindPackageDrogon_pined_dir)
    unset(_FalconFindPackageDrogon_pinned)
endif()

# Route 1 can define Drogon::Drogon without Drogon_FOUND when the package's
# dependency chain aborts after its targets were created (vcpkg's
# DrogonConfig on Windows; run 48788713225). The target is then the complete
# package: FPHSA as the last command of the module resolve reaches the caller
# by return(), so a target without it means the module was not the one that
# ran.
if(TARGET Drogon::Drogon)
    set(Drogon_FOUND TRUE)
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
