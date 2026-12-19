cmake_minimum_required(VERSION 3.15)
project(libfalconnects VERSION 0.1.0 LANGUAGES CXX)

# Falcon::connects 独立构建入口（DLC-070）。零第三方依赖：不链接下载引擎、
# 账号或 Qt，也不引入 falcon_core / falcon_protocols。设备身份、发现、通道、
# 组和权限在 DLC-071～077 迁入时再按需添加依赖。

add_library(falcon_connects src/connects.cpp)
add_library(Falcon::connects ALIAS falcon_connects)
set_target_properties(falcon_connects PROPERTIES EXPORT_NAME connects)

target_compile_features(falcon_connects PUBLIC cxx_std_17)
target_include_directories(falcon_connects PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:include>
)
if(MSVC)
    # 公共头含 UTF-8 注释，MSVC 消费方需显式源码编码。
    target_compile_options(falcon_connects PUBLIC /utf-8)
endif()

include(GNUInstallDirs)
install(TARGETS falcon_connects EXPORT FalconConnectsTargets
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)
install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(EXPORT FalconConnectsTargets NAMESPACE Falcon::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconConnects)

include(CMakePackageConfigHelpers)
configure_package_config_file(
    ${CMAKE_CURRENT_SOURCE_DIR}/FalconConnectsConfig.cmake.in
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConnectsConfig.cmake
    INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconConnects
)
write_basic_package_version_file(
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConnectsConfigVersion.cmake
    VERSION ${PROJECT_VERSION}
    COMPATIBILITY SameMajorVersion
)
install(FILES
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConnectsConfig.cmake
    ${CMAKE_CURRENT_BINARY_DIR}/FalconConnectsConfigVersion.cmake
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconConnects
)
