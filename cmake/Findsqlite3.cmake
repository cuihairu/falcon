# Findsqlite3.cmake — case variant for redirected requests (the dependency
# is spelled "SQLite3" in DrogonConfig, but redirect lookup is literal).
#
# On case-insensitive filesystems (macOS APFS default) this file is also
# what find_package(SQLite3) in module mode resolves to — it shadows the
# shipped FindSQLite3 module whenever cmake/ is on CMAKE_MODULE_PATH. A
# bare set(SQLite3_FOUND FALSE) here therefore killed every such lookup
# and defused DrogonConfig into "Drogon not found" on macOS only (run
# 48688957402), while case-sensitive Linux kept working via the shipped
# module — the exact red/green split of that run.
#
# So this module must produce the same result as the shipped one: delegate
# to it. The file still exists for literal lowercase redirect lookups, and
# the probe stays a real one everywhere.
include(${CMAKE_ROOT}/Modules/FindSQLite3.cmake)
