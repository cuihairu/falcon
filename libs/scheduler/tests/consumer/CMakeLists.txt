cmake_minimum_required(VERSION 3.15)
project(falcon_scheduler_consumer LANGUAGES CXX)

find_package(FalconScheduler CONFIG REQUIRED)

add_executable(falcon_scheduler_consumer main.cpp)
target_link_libraries(falcon_scheduler_consumer PRIVATE Falcon::scheduler)
target_compile_features(falcon_scheduler_consumer PRIVATE cxx_std_17)
