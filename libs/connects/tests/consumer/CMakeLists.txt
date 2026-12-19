cmake_minimum_required(VERSION 3.15)
project(falcon_connects_consumer LANGUAGES CXX)

# 独立外部工程：只 find_package(FalconConnects) 并链接 Falcon::connects，
# 用于验证 DLC-070「外部程序仅链接 connects 即可初始化和关闭」与依赖隔离。
find_package(FalconConnects CONFIG REQUIRED)

add_executable(falcon_connects_consumer main.cpp)
target_link_libraries(falcon_connects_consumer PRIVATE Falcon::connects)
target_compile_features(falcon_connects_consumer PRIVATE cxx_std_17)
