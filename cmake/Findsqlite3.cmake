# Findsqlite3.cmake — case variant of FindSQLite3; reached by any
# find_package(SQLite3) that resolves into this directory (fs case fold,
# redirect) or by DrogonConfig through CMAKE_MODULE_PATH.
#
# falcon never uses Drogon's sqlite3 ORM (accountd opens its DB itself):
# - DrogonConfig's find_dependency(SQLite3) (bare, not REQUIRED) must not
#   abort: an absent sqlite3 is reported found with an empty target.
# - Drogon's own FindSQLite3 (LuaDist) builds SQLite3_lib from
#   SQLITE3_LIBRARIES, which becomes ...-NOTFOUND and reaches the link line
#   as `-lSQLite3_lib` (macOS ld, run 48698747497). The empty target with
#   that name is harmless for the project: nothing links SQLite3_lib.
# - Anything else (find_package(SQLite3 REQUIRED) in the project) is
#   delegated to the shipped module, so FPHSA and SQLite::SQLite3 stay real;
#   a REQUIRED miss still fails.
#
# Re-entry safe: the delegated find_package(SQLite3) skips this same file.
find_package(SQLite3 QUIET)
if(NOT SQLite3_FOUND)
    set(SQLite3_FOUND TRUE)
    if(NOT TARGET SQLite3_lib)
        add_library(SQLite3_lib INTERFACE IMPORTED)
    endif()
endif()
