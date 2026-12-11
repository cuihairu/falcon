# Findsqlite3.cmake — case variant of CMake's FindSQLite3, for package
# configs that reach into this directory (DrogonConfig prepends its own dir
# to CMAKE_MODULE_PATH; FalconFindPackageDrogon.cmake re-prepends this one
# so Drogon's LuaDist FindSQLite3, which builds a broken SQLite3_lib, is not
# picked instead).
#
# The delegated find_package(SQLite3) re-resolves to this same file on a
# case-insensitive file system, so a second entry reports not found instead
# of recursing.
if(_FalconFindsqlite3_in_progress)
    set(SQLite3_FOUND FALSE)
    return()
endif()
set(_FalconFindsqlite3_in_progress TRUE)
find_package(SQLite3 QUIET)
unset(_FalconFindsqlite3_in_progress)
