cmake_minimum_required(VERSION 3.15)

project(falcon-drives-plugins
    VERSION 0.1.0
    DESCRIPTION "Drives SPI plugins (cloud storage / resource search / config storage)"
    LANGUAGES CXX
)

# ============================================================================
# 统一构建产物目录：构建树内 falcon/plugins/
# 门面 PluginLoader 会从可执行文件同级的 falcon/plugins 或环境变量发现它们。
# ============================================================================
set(FALCON_DRIVES_PLUGIN_OUTPUT_DIR "${CMAKE_BINARY_DIR}/falcon/plugins"
    CACHE PATH "Output directory for Falcon drives plugins")
file(MAKE_DIRECTORY "${FALCON_DRIVES_PLUGIN_OUTPUT_DIR}")

# 多配置生成器（Visual Studio / Ninja Multi-Config 等 MSBuild 族）把 MODULE
# 落在 per-config 子目录 falcon/plugins/<Config>/；而测试的 FALCON_PLUGIN_DIR
# 是无 genex 的静态路径（gtest_discover_tests 的 PROPERTIES 在构建/发现期
# 求值，$<CONFIG>/$<TARGET_FILE_DIR:...> 的 per-config 后缀丢失，本地 Ninja
# Multi-Config 与 run 46808549761 Windows 全灭实证）——每份插件额外平铺一份
# 到无配置父目录兜底，任何生成器/配置组合下 loader 都能发现。
# add_custom_command(TARGET) 必须与创建 target 同目录，故做成函数由各子目录
# 在定义 target 后调用；函数须先于 add_subdirectory 定义。
function(falcon_drives_plugin_flat_copy _falcon_plugin_target)
    add_custom_command(TARGET ${_falcon_plugin_target} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy
                "$<TARGET_FILE:${_falcon_plugin_target}>"
                "${FALCON_DRIVES_PLUGIN_OUTPUT_DIR}/")
endfunction()

# 插件是 MODULE（共享对象）目标：宿主库以静态形态被链入时其对象必须
# 位置无关，否则链接报 R_X86_64_PC32（recompile with -fPIC）。静态构建
# 下 libs/* 只在 BUILD_SHARED_LIBS 时开 PIC，这里对被链入的宿主库显式
# 置位（属性在 generate 期消费，先于本目录定义亦可生效）。
if(TARGET falcon_core)
    set_property(TARGET falcon_core PROPERTY POSITION_INDEPENDENT_CODE ON)
endif()

if(FALCON_ENABLE_CLOUD_STORAGE)
    add_subdirectory(cloud_storage)
endif()

if(FALCON_ENABLE_RESOURCE_SEARCH)
    add_subdirectory(resource_search)
endif()

if(FALCON_ENABLE_CONFIG_MANAGER)
    add_subdirectory(config_storage)
endif()
