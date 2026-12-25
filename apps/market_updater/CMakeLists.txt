cmake_minimum_required(VERSION 3.15)

# Independent market updater (PLUGIN-MARKET-001, slice 2): a small standalone
# binary that owns the whole fetch -> verify -> install chain, so the running
# application never touches a freshly downloaded library.
find_package(CURL QUIET)
find_package(nlohmann_json REQUIRED)

if(NOT TARGET falcon_drives)
    find_package(FalconDrives CONFIG REQUIRED)
    add_library(falcon_drives ALIAS Falcon::drives)
endif()

add_executable(falcon-market-updater
    src/main.cpp
)

target_compile_features(falcon-market-updater PRIVATE cxx_std_17)

target_link_libraries(falcon-market-updater
    PRIVATE
        falcon_drives
        nlohmann_json::nlohmann_json
)

if(CURL_FOUND)
    target_link_libraries(falcon-market-updater PRIVATE CURL::libcurl)
    target_compile_definitions(falcon-market-updater PRIVATE FALCON_HAS_CURL=1)
endif()

include(GNUInstallDirs)
install(TARGETS falcon-market-updater
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
