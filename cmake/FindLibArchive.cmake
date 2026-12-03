# FindLibArchive.cmake
# ----------------------------------------------------------------------------
# Locate the libarchive multi-format archive library (zip/7z/tar/rar5 reader).
# Produces the standard find-module interface:
#   LibArchive_FOUND        - system has libarchive
#   LibArchive_VERSION      - library version string (best effort)
#   LibArchive::LibArchive  - imported target to link against
#
# Resolution order:
#   1. pkg-config (libarchive pc file, authoritative include/lib/version)
#   2. plain find_path/find_library on default prefixes (fallback)
# ----------------------------------------------------------------------------

include(FindPackageHandleStandardArgs)

# Nothing cached yet: try pkg-config first.
if(NOT LibArchive_FOUND)
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(PC_LIBARCHIVE QUIET libarchive)
    endif()
endif()

find_path(LibArchive_INCLUDE_DIR
    NAMES archive.h archive_entry.h
    HINTS ${PC_LIBARCHIVE_INCLUDEDIR} ${PC_LIBARCHIVE_INCLUDE_DIRS}
    PATHS /usr/include /usr/local/include
)

find_library(LibArchive_LIBRARY
    NAMES archive libarchive
    HINTS ${PC_LIBARCHIVE_LIBDIR} ${PC_LIBARCHIVE_LIBRARY_DIRS}
    PATHS /usr/lib/x86_64-linux-gnu /usr/lib /usr/local/lib
)

set(LibArchive_VERSION ${PC_LIBARCHIVE_VERSION})
if(NOT LibArchive_VERSION AND LibArchive_INCLUDE_DIR)
    # Best effort from config.h when pkg-config is unavailable.
    if(EXISTS "${LibArchive_INCLUDE_DIR}/archive.h")
        file(STRINGS "${LibArchive_INCLUDE_DIR}/archive.h" _ver_lines
             REGEX "ARCHIVE_VERSION_ONLY_STRING|ARCHIVE_VERSION_STRING")
        foreach(_line IN LISTS _ver_lines)
            string(REGEX MATCH "[0-9]+\\.[0-9]+\\.[0-9]+" _ver "${_line}")
            if(_ver)
                set(LibArchive_VERSION "${_ver}")
                break()
            endif()
        endforeach()
    endif()
endif()

find_package_handle_standard_args(LibArchive
    REQUIRED_VARS LibArchive_LIBRARY LibArchive_INCLUDE_DIR
    VERSION_VAR LibArchive_VERSION
)

if(LibArchive_FOUND)
    if(NOT TARGET LibArchive::LibArchive)
        add_library(LibArchive::LibArchive UNKNOWN IMPORTED)
        set_target_properties(LibArchive::LibArchive PROPERTIES
            IMPORTED_LOCATION "${LibArchive_LIBRARY}"
            INTERFACE_INCLUDE_DIRECTORIES "${LibArchive_INCLUDE_DIR}"
        )
    endif()
    mark_as_advanced(LibArchive_INCLUDE_DIR LibArchive_LIBRARY)
endif()
