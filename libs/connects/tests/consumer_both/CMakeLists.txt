cmake_minimum_required(VERSION 3.15)
project(falcon_download_connects_consumer LANGUAGES CXX)

# DLC-078：下载与互联并存配置下的无账号烟测。两个包独立
# find_package，互不通过旧别名传递依赖。
find_package(FalconDownload CONFIG REQUIRED)
find_package(FalconConnects CONFIG REQUIRED)

add_executable(falcon_download_connects_consumer main.cpp)
target_link_libraries(falcon_download_connects_consumer
    PRIVATE Falcon::download Falcon::connects)
target_compile_features(falcon_download_connects_consumer PRIVATE cxx_std_17)
