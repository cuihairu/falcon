cmake_minimum_required(VERSION 3.15)
project(libfalconnects VERSION 0.1.0 LANGUAGES CXX)

# Falcon::connects 独立构建入口（DLC-070）+ 设备身份与设备目录（DLC-071）
# + 候选端点发现（DLC-072）+ 配对与信任建立（DLC-073）
# + 设备通道与直接连接（DLC-074）+ NAT 探测与中继回退（DLC-075）
# + 组成员与撤销传播（DLC-076）+ 能力授权与权限同步（DLC-077）
# + 代取租约（DLC-090/091/092）与崩溃恢复范围（DLC-093）。
# 依赖边界：不链接下载引擎、账号或 Qt，也不引入 falcon_core / falcon_protocols。
# DLC-071 起设备身份使用 OpenSSL Ed25519（仅加密库，非下载/账号/Qt 依赖）。

find_package(OpenSSL REQUIRED)

add_library(falcon_connects
    src/connects.cpp
    src/pairing_types.cpp
    src/identity.cpp
    src/discovery.cpp
    src/pairing.cpp
    src/channel.cpp
    src/nat.cpp
    src/group.cpp
    src/permission.cpp
    src/delegation.cpp
    src/fetch_result.cpp
    src/fetch_recovery.cpp
    src/devices/device_directory.cpp
)
# DLC-107f: the pairing/display helpers moved here still declare their types in
# the protocols headers; include that tree privately (no target dependency).
target_include_directories(falcon_connects PRIVATE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../protocols/include>)

add_library(Falcon::connects ALIAS falcon_connects)
set_target_properties(falcon_connects PROPERTIES EXPORT_NAME connects)

target_compile_features(falcon_connects PUBLIC cxx_std_17)
target_include_directories(falcon_connects
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(falcon_connects PRIVATE OpenSSL::Crypto)
# 静态库把 OpenSSL 带入导出闭包的引用：用 PRIVATE + 导出集标注供消费方解析。
set(FALCON_CONNECTS_NEEDS_OPENSSL ON)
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
