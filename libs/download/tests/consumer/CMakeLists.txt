cmake_minimum_required(VERSION 3.15)
project(falcon_download_consumer LANGUAGES CXX)

find_package(Falcon CONFIG REQUIRED)

add_executable(falcon_download_consumer main.cpp)
target_link_libraries(falcon_download_consumer PRIVATE Falcon::download)
target_compile_features(falcon_download_consumer PRIVATE cxx_std_17)
