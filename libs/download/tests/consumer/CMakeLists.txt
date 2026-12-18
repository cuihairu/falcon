cmake_minimum_required(VERSION 3.15)
project(falcon_download_consumer LANGUAGES CXX)

option(FALCON_DOWNLOAD_USE_MONOREPO_PACKAGE
    "Consume Falcon::download from the complete Falcon package" OFF)
if(FALCON_DOWNLOAD_USE_MONOREPO_PACKAGE)
    find_package(Falcon CONFIG REQUIRED)
else()
    find_package(FalconDownload CONFIG REQUIRED)
endif()

add_executable(falcon_download_consumer main.cpp)
target_link_libraries(falcon_download_consumer PRIVATE Falcon::download)
target_compile_features(falcon_download_consumer PRIVATE cxx_std_17)
