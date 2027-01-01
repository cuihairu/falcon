# Single source of truth for the Falcon product version.
#
# Reads FALCON_VERSION_STRING from libs/core/include/falcon/version.hpp so the
# core library, desktop app, CLI, daemon, MCP server and packaging cannot drift
# into publishing different version numbers.
#
# Exposes:
#   FALCON_PROJECT_VERSION   e.g. 0.1.0
#   FALCON_VERSION_MAJOR
#   FALCON_VERSION_MINOR
#   FALCON_VERSION_PATCH

if(DEFINED FALCON_PROJECT_VERSION AND NOT FALCON_FORCE_READ_VERSION)
    return()
endif()

set(_falcon_version_header
    "${CMAKE_CURRENT_LIST_DIR}/../libs/core/include/falcon/version.hpp")
file(READ "${_falcon_version_header}" _falcon_version_content)
string(REGEX MATCH
    "#define FALCON_VERSION_STRING \"([0-9]+\\.[0-9]+\\.[0-9]+)\""
    _falcon_version_match "${_falcon_version_content}")
if(NOT _falcon_version_match)
    message(FATAL_ERROR
        "Cannot parse FALCON_VERSION_STRING from ${_falcon_version_header}")
endif()

set(FALCON_PROJECT_VERSION "${CMAKE_MATCH_1}")
string(REPLACE "." ";" _falcon_version_parts "${FALCON_PROJECT_VERSION}")
list(GET _falcon_version_parts 0 FALCON_VERSION_MAJOR)
list(GET _falcon_version_parts 1 FALCON_VERSION_MINOR)
list(GET _falcon_version_parts 2 FALCON_VERSION_PATCH)

unset(_falcon_version_content)
unset(_falcon_version_match)
unset(_falcon_version_parts)
unset(_falcon_version_header)
