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
# (libdrogon on Unix, drogon.* on Windows).

include(FindPackageHandleStandardArgs)

set(_FalconFindDrogon_hints "")
if(Drogon_DIR)
    list(APPEND _FalconFindDrogon_hints ${Drogon_DIR})
endif()
if(Drogon_ROOT)
    list(APPEND _FalconFindDrogon_hints ${Drogon_ROOT}/include ${Drogon_ROOT}/lib)
endif()
if(CMAKE_PREFIX_PATH)
    foreach(_FalconFindDrogon_prefix IN LISTS CMAKE_PREFIX_PATH)
        list(APPEND _FalconFindDrogon_hints ${_FalconFindDrogon_prefix})
    endforeach()
endif()

find_path(Drogon_INCLUDE_DIR
    NAMES drogon/HttpAppFramework.h
    HINTS ${_FalconFindDrogon_hints}
    PATH_SUFFIXES include include/drogon
)
find_library(Drogon_LIBRARY
    NAMES drogon libdrogon
    HINTS ${_FalconFindDrogon_hints}
    PATH_SUFFIXES lib lib/${CMAKE_LIBRARY_ARCHITECTURE} share/drogon
)

# Fallback: a Drogon_DIR pointing into <prefix>/lib/cmake/Drogon or
# <prefix>/share/drogon puts the library beside that cmake dir, not under a
# CMAKE_PREFIX_PATH root, so search the config layout's lib dir explicitly.
if(Drogon_DIR AND NOT Drogon_LIBRARY)
    get_filename_component(_FalconFindDrogon_prefix "${Drogon_DIR}/../.." ABSOLUTE)
    find_library(Drogon_LIBRARY
        NAMES drogon libdrogon
        HINTS ${_FalconFindDrogon_prefix}
        PATH_SUFFIXES lib lib/${CMAKE_LIBRARY_ARCHITECTURE} bin
        NO_DEFAULT_PATH
    )
    unset(_FalconFindDrogon_prefix)
endif()

unset(_FalconFindDrogon_hints)
unset(_FalconFindDrogon_prefix)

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
