cmake_minimum_required(VERSION 3.15)
project(falcon_download_smoke_consumer LANGUAGES CXX)

# DLC-078：只装下载配置下的无账号烟测。只链接 Falcon::download，
# 不启动网络、不引用 daemon、账号或互联类型。
find_package(FalconDownload CONFIG REQUIRED)

add_executable(falcon_download_smoke_consumer main.cpp)
target_link_libraries(falcon_download_smoke_consumer PRIVATE Falcon::download)
target_compile_features(falcon_download_smoke_consumer PRIVATE cxx_std_17)
