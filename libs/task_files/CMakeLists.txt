add_library(falcon_task_files STATIC trash_store.cpp)
target_include_directories(falcon_task_files PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_link_libraries(falcon_task_files PRIVATE Falcon::core nlohmann_json::nlohmann_json)
target_compile_features(falcon_task_files PUBLIC cxx_std_17)
