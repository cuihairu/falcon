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
