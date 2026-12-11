# FindDrogon.cmake — reached only through DrogonConfig's redirects (CMake
# 3.30+ follow_redirects), when a dependency request for "Drogon" is
# redirected from the project's module dir into the config-loading dir.
# Re-enter the guarded loader; the loader appends this dir to
# CMAKE_MODULE_PATH so the redirect cannot loop back here.
include(${CMAKE_CURRENT_LIST_DIR}/FalconFindPackageDrogon.cmake)
