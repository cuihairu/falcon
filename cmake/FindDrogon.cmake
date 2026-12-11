# FindDrogon.cmake — Drogon by include dir + library, no config file
# (reached from FalconFindPackageDrogon.cmake when no config was found).
#
# Why the config is not always used: DrogonConfig.cmake lists every
# build-time dependency as find_dependency (vcpkg v1.9.14: Jsoncpp,
# Trantor, UUID, ZLIB, SQLite3, Brotli, Threads, Filesystem; some
# REQUIRED). On the Windows/macOS CI runners the load aborts on one of them
# and no config can be loaded for the rest of the run (run 48688957402:
# "Drogon not found" + the stamp assertion fails). falcon-accountd only
# needs the HTTP framework and the ORM headers; sqlite3 is linked by the
# project itself.
#
# So: locate the include dir + library, and let the caller compile
# header_probe.cpp against Drogon::Drogon. Any missing transitive dependency
# then fails at link/test time with its own message instead of the package
# being silently skipped.
#
# Drogon_DIR / Drogon_ROOT / CMAKE_PREFIX_PATH (incl. vcpkg's
# .../share/drogon) are searched; the library name differs by platform
# (libdrogon on Unix, drogon.lib on Windows whatever the library suffix
# the loaded toolchain would produce).

# _falcon_find_drogon_in_dir(<dir>): find drogon's header and library under
# one prefix dir. The candidates are checked directly: in one find call
# HINTS and PATHS are searched per keyword word, so a miss under an early
# word falls through to the default paths (/usr/include) before the later
# words are tried.
macro(_falcon_find_drogon_in_dir _dir)
    set(_FalconFindDrogon_inc_dirs
        "${_dir}/include" "${_dir}/share/drogon/include"
        "${_dir}/share/drogon")
    set(_FalconFindDrogon_lib_dirs
        "${_dir}/lib" "${_dir}/lib64"
        "${_dir}/lib/${CMAKE_LIBRARY_ARCHITECTURE}"
        "${_dir}/share/drogon/lib" "${_dir}/share/drogon")
    # Drop a stale hit from an earlier configure or another root (a
    # libdrogon installed under one prefix, never /usr/include).
    if(Drogon_INCLUDE_DIR AND NOT EXISTS
       "${Drogon_INCLUDE_DIR}/drogon/HttpAppFramework.h")
        set(Drogon_INCLUDE_DIR Drogon_INCLUDE_DIR-NOTFOUND CACHE PATH "" FORCE)
    endif()
    # Windows: the MSVC and clang-cl forms first (with clang-cl
    # CMAKE_LIBRARY_ARCHITECTURE can be a GNU triple that the cl link
    # lines do not use).
    if(WIN32)
        set(_FalconFindDrogon_lib_dirs
            "${_dir}/lib" "${_dir}/lib/${CMAKE_LIBRARY_ARCHITECTURE}"
            "${_dir}/share/drogon" "${_dir}/share/drogon/lib")
    endif()
    if(NOT Drogon_INCLUDE_DIR)
        foreach(_FalconFindDrogon_d IN LISTS _FalconFindDrogon_inc_dirs)
            if(EXISTS "${_FalconFindDrogon_d}/drogon/HttpAppFramework.h")
                set(Drogon_INCLUDE_DIR "${_FalconFindDrogon_d}"
                    CACHE PATH "Drogon include dir" FORCE)
                break()
            endif()
        endforeach()
    endif()
    if(NOT Drogon_LIBRARY)
        foreach(_FalconFindDrogon_d IN LISTS _FalconFindDrogon_lib_dirs)
            foreach(_FalconFindDrogon_name drogon libdrogon)
                if(EXISTS "${_FalconFindDrogon_d}/${_FalconFindDrogon_name}.lib")
                    set(Drogon_LIBRARY
                        "${_FalconFindDrogon_d}/${_FalconFindDrogon_name}.lib"
                        CACHE FILEPATH "Drogon library" FORCE)
                    break()
                endif()
            endforeach()
            if(Drogon_LIBRARY)
                break()
            endif()
        endforeach()
    endif()
    # The platform suffix, for Linux (libdrogon.so) and macOS installs.
    if(NOT Drogon_LIBRARY)
        foreach(_FalconFindDrogon_d IN LISTS _FalconFindDrogon_lib_dirs)
            find_library(Drogon_LIBRARY NAMES drogon libdrogon
                HINTS "${_FalconFindDrogon_d}" NO_DEFAULT_PATH)
            if(Drogon_LIBRARY)
                break()
            endif()
        endforeach()
    endif()
    unset(_FalconFindDrogon_inc_dirs)
    unset(_FalconFindDrogon_lib_dirs)
    unset(_FalconFindDrogon_d)
    unset(_FalconFindDrogon_name)
endmacro()

include(FindPackageHandleStandardArgs)

# The proxy finds this module by CMAKE_MODULE_PATH and restores the path
# before this call runs; it hands over where the package config said the
# package lives. Drogon_DIR here is the cache value (possibly NOT_FOUND).
set(_FalconFindDrogon_pined_dir "")
if(_FalconFindPackageDrogon_pinned AND
   NOT _FalconFindPackageDrogon_pinned STREQUAL "-")
    set(_FalconFindDrogon_pined_dir "${_FalconFindPackageDrogon_pinned}")
elseif(Drogon_DIR)
    set(_FalconFindDrogon_pined_dir "${Drogon_DIR}")
endif()

# Package config dirs first (where DrogonConfig told us it lives), then
# every CMAKE_PREFIX_PATH root; each root is searched relative to itself.
set(_FalconFindDrogon_config_dirs "")
if(Drogon_DIR)
    list(APPEND _FalconFindDrogon_config_dirs ${Drogon_DIR})
endif()
if(_FalconFindDrogon_pined_dir AND
   NOT _FalconFindDrogon_pined_dir IN_LIST _FalconFindDrogon_config_dirs)
    list(APPEND _FalconFindDrogon_config_dirs ${_FalconFindDrogon_pined_dir})
endif()
set(_FalconFindDrogon_prefixes "")
if(Drogon_ROOT)
    list(APPEND _FalconFindDrogon_prefixes ${Drogon_ROOT})
endif()
foreach(_FalconFindDrogon_prefix IN LISTS CMAKE_PREFIX_PATH)
    if(IS_ABSOLUTE "${_FalconFindDrogon_prefix}")
        list(APPEND _FalconFindDrogon_prefixes ${_FalconFindDrogon_prefix})
    endif()
endforeach()

# One search per package config dir and per prefix root. vcpkg's documented
# Drogon_DIR is <root>/share/drogon (= <root>/share/drogon/cmake); CMake's
# own export puts the config under <prefix>/lib/cmake/Drogon, whose prefix
# is two levels up. The levels are stripped by regex: a '..' path segment
# (or suffix) makes CMake drop that search location.
foreach(_FalconFindDrogon_cfg IN LISTS _FalconFindDrogon_config_dirs)
    set(_FalconFindDrogon_root_hint "${_FalconFindDrogon_cfg}")
    string(REGEX REPLACE "/(share|lib)/(cmake/)?Drogon/*$" ""
        _FalconFindDrogon_lib_hint "${_FalconFindDrogon_root_hint}")
    if(_FalconFindDrogon_lib_hint STREQUAL _FalconFindDrogon_root_hint)
        string(REGEX REPLACE "/[^/]*/*$" ""
            _FalconFindDrogon_lib_hint "${_FalconFindDrogon_root_hint}")
    endif()
    _falcon_find_drogon_in_dir("${_FalconFindDrogon_root_hint}")
    _falcon_find_drogon_in_dir("${_FalconFindDrogon_lib_hint}")
endforeach()
foreach(_FalconFindDrogon_root IN LISTS _FalconFindDrogon_prefixes)
    _falcon_find_drogon_in_dir("${_FalconFindDrogon_root}")
endforeach()
unset(_FalconFindDrogon_cfg)
unset(_FalconFindDrogon_lib_hint)
unset(_FalconFindDrogon_root_hint)
unset(_FalconFindDrogon_root)
unset(_FalconFindDrogon_prefixes)
unset(_FalconFindDrogon_config_dirs)

find_package_handle_standard_args(Drogon
    REQUIRED_VARS Drogon_INCLUDE_DIR Drogon_LIBRARY
)

if(Drogon_FOUND AND NOT TARGET Drogon::Drogon)
    # The caller's header probe writes nothing into the package tree, so the
    # repo-wide -Wconversion gate is not applied to Drogon's own headers.
    add_library(Drogon::Drogon INTERFACE IMPORTED)
    set_target_properties(Drogon::Drogon PROPERTIES
        INTERFACE_INCLUDE_DIRECTORIES "${Drogon_INCLUDE_DIR}"
        INTERFACE_LINK_LIBRARIES "${Drogon_LIBRARY}")
endif()

mark_as_advanced(Drogon_INCLUDE_DIR Drogon_LIBRARY)
unset(_FalconFindDrogon_pined_dir)
