cmake_minimum_required(VERSION 3.15)

project(libfalcon-storage
    VERSION 0.1.0
    DESCRIPTION "Falcon storage and resource browser library"
    LANGUAGES CXX
)

# MSVC：源码/执行字符集统一 UTF-8。全库注释与字符串字面量携带 UTF-8
# 中文，无 BOM 时 MSVC 按 locale 代码页解码（zh-CN CP936 双字节配对
# 可吞换行/引号 → C4819/C2001 类红面），/utf-8 消除 locale 依赖。
# 独立 configure（vcpkg 端口形态）不经根 CMakeLists，必须自带
if(MSVC)
    add_compile_options(/utf-8)
endif()

# ============================================================================
# Shared-build wiring（BUILD_SHARED_LIBS=ON，vcpkg 动态 triplet 形态）
#
# PIC 开关只挂共享构建——静态构建整块跳过（零行为变化）。共享形态下
# 库对象必须位置无关
# ============================================================================
if(BUILD_SHARED_LIBS)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# ============================================================================
# Export set anchor（先于一切 install 计算）
#
# monorepo 树内（根已建 falcon_core）沿用 FalconTargets 单体导出（#12
# 消费路径零变化）；独立 configure（vcpkg 端口形态，本包为顶层 project）
# 自带 FalconStorageTargets 每包导出集。判定锚 = TARGET falcon_core
# （根必然已建该目标，端口树内必然没有——不引入第二个真值来源）。
# 与 protocols 的 FALCON_PROTOCOLS_EXPORT_SET 同构
# ============================================================================

if(TARGET falcon_core)
    set(FALCON_STORAGE_EXPORT_SET FalconTargets)
    set(FALCON_STORAGE_STANDALONE OFF)
else()
    set(FALCON_STORAGE_EXPORT_SET FalconStorageTargets)
    set(FALCON_STORAGE_STANDALONE ON)
endif()

# ============================================================================
# 独立 configure 自足块（vcpkg 端口形态）
#
# monorepo 树内根已做过全部 find_package，整块跳过（零行为变化）；
# 独立形态下补齐本包消费的 finder 与上游包。option 只在未定义时兜底
# （与根 CMakeLists 的 option 同值）。OpenSSL 的查找在下方既有位置
# （monorepo/独立两形态同走，不在此重复）
# ============================================================================

if(NOT DEFINED FALCON_ENABLE_RESOURCE_BROWSER)
    set(FALCON_ENABLE_RESOURCE_BROWSER ON)
endif()
# per-provider 兜底（vcpkg feature 映射面，§5.2；monorepo 下根目录
# option 已定义，端口树内在此补默认 ON）
foreach(_provider S3 OSS COS KODO UPYUN)
    if(NOT DEFINED FALCON_ENABLE_STORAGE_${_provider})
        set(FALCON_ENABLE_STORAGE_${_provider} ON)
    endif()
endforeach()
if(NOT DEFINED FALCON_ENABLE_FAILURE_INJECTION)
    set(FALCON_ENABLE_FAILURE_INJECTION OFF)
endif()

if(NOT TARGET falcon_core)
    find_package(FalconCore CONFIG REQUIRED)
    # 本包既有链接点裸写 falcon_core——独立 configure 下以别名对齐
    # Falcon::core（目录级即可：消费方全在本目录子树内）
    add_library(falcon_core ALIAS Falcon::core)
    find_package(nlohmann_json QUIET)
    # 查找门与链接点同条件（RESOURCE_BROWSER 是本包唯一 curl 消费方；
    # 与根 cmake/Dependencies.cmake 的门不同——根按全包消费方求并集）
    if(FALCON_ENABLE_RESOURCE_BROWSER)
        # Same escape hatch as libs/protocols: a CURLConfig.cmake without a
        # version anchor is accepted once its find_dependency(OpenSSL) has
        # already run, yet the imported target it defines stays in place.
        set(CURL_NO_CURL_CMAKE ON)
        find_package(CURL QUIET)
    endif()
endif()

# 故障注入宏与根目录同款触发条件，且必须先于本目录一切 add_library
# （injection.hpp 被 6 个 storage 浏览器插件与 storage_injection_test
# 消费——放晚了会导致库与测试 TU 的内联布局分叉，ODR 红线）。
# monorepo 下根目录已在 add_subdirectory 前全局定义，此处跳过以免
# 重复 -D 令本包全部 TU 重编
if(NOT TARGET falcon_core
        AND (FALCON_ENABLE_FAILURE_INJECTION OR FALCON_BUILD_TESTS))
    add_compile_definitions(FALCON_FAILURE_INJECTION=1)
endif()

# ============================================================================
# Storage library
# ============================================================================

add_library(falcon_storage
    src/resource_browser.cpp
    src/resource_browser_utils.cpp
    src/storage_presets.cpp
)

add_library(Falcon::storage ALIAS falcon_storage)

# 导出名与文档/别名一致（Falcon::storage），理由同 falcon_core
set_target_properties(falcon_storage PROPERTIES EXPORT_NAME storage)

target_include_directories(falcon_storage
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(falcon_storage PUBLIC cxx_std_17)

# Prevent Windows.h from defining min/max macros
if(WIN32)
    target_compile_definitions(falcon_storage PUBLIC NOMINMAX)
endif()

if(BUILD_SHARED_LIBS)
    # MSVC 共享库导出接线：FALCON_EXPORTS/FALCON_IMPORTS 宏全库零消费
    # （无任何 __declspec 接线），共享构建导出表为空 = 坏 DLL。CMake 在
    # MSVC 构建期枚举符号生成 .def 自动导出（非 MSVC 平台忽略此属性）
    set_target_properties(falcon_storage PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

find_package(OpenSSL QUIET)

target_link_libraries(falcon_storage
    PUBLIC
        falcon_core
)

if(FALCON_ENABLE_RESOURCE_BROWSER)
    if(NOT CURL_FOUND OR NOT nlohmann_json_FOUND)
        message(WARNING "Resource browser requires libcurl and nlohmann_json; disabling FALCON_ENABLE_RESOURCE_BROWSER")
        set(FALCON_ENABLE_RESOURCE_BROWSER OFF CACHE BOOL "Enable resource browser functionality" FORCE)
    else()
        # per-provider 拆分（§5.2）：宏定义点 = 对应源文件编译点（宏为真
        # 必有对象存在——注册 lambda 与测试 TU 才可安全引用类名）
        target_sources(falcon_storage PRIVATE
            plugins/ftp_browser.cpp
            plugins/webdav/webdav_browser.cpp
        )
        if(FALCON_ENABLE_STORAGE_S3)
            target_sources(falcon_storage PRIVATE plugins/s3/s3_browser.cpp)
            target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_S3)
        endif()
        target_link_libraries(falcon_storage PUBLIC CURL::libcurl nlohmann_json::nlohmann_json)
        target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_RESOURCE_BROWSER)

        # 签名/哈希五浏览器（OSS/COS/Kodo/Upyun 走 OpenSSL；S3 匿名路径
        # 可无 OpenSSL，SigV4 签名面同块）——五 provider 全关时整块跳过
        set(FALCON_STORAGE_CRYPTO_PROVIDERS OFF)
        if(FALCON_ENABLE_STORAGE_S3
                OR FALCON_ENABLE_STORAGE_OSS
                OR FALCON_ENABLE_STORAGE_COS
                OR FALCON_ENABLE_STORAGE_KODO
                OR FALCON_ENABLE_STORAGE_UPYUN)
            set(FALCON_STORAGE_CRYPTO_PROVIDERS ON)
        endif()
        if(OPENSSL_FOUND AND TARGET OpenSSL::Crypto AND FALCON_STORAGE_CRYPTO_PROVIDERS)
            if(FALCON_ENABLE_STORAGE_S3)
                target_sources(falcon_storage PRIVATE plugins/s3/s3_authenticator.cpp)
            endif()
            if(FALCON_ENABLE_STORAGE_OSS)
                target_sources(falcon_storage PRIVATE plugins/oss/oss_browser.cpp)
                target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_OSS)
            endif()
            if(FALCON_ENABLE_STORAGE_COS)
                target_sources(falcon_storage PRIVATE plugins/cos/cos_browser.cpp)
                target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_COS)
            endif()
            if(FALCON_ENABLE_STORAGE_KODO)
                target_sources(falcon_storage PRIVATE plugins/kodo/kodo_browser.cpp)
                target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_KODO)
            endif()
            if(FALCON_ENABLE_STORAGE_UPYUN)
                target_sources(falcon_storage PRIVATE plugins/upyun/upyun_browser.cpp)
                target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_UPYUN)
            endif()
            target_link_libraries(falcon_storage PUBLIC OpenSSL::Crypto)
            target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_CRYPTO_STORAGE_BROWSERS)
        elseif(NOT FALCON_STORAGE_CRYPTO_PROVIDERS)
            message(STATUS "All crypto storage providers disabled: OSS/COS/Kodo/Upyun/S3-auth browsers will not be built")
        else()
            message(STATUS "OpenSSL not found: OSS/COS/Kodo/Upyun browsers will not be built")
        endif()

        # SFTP browser（libssh2：CONFIG 查找命中 vcpkg 安装；pkg-config
        # 兜底覆盖发行版自装形态）。PRIVATE 依赖但静态布局仍进导出闭包
        # ——消费方由 FalconConfig 经 FALCON_PACKAGE_NEEDS_LIBSSH2 重建
        find_package(libssh2 CONFIG QUIET)
        if(NOT TARGET Libssh2::libssh2)
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(LIBSSH2 QUIET IMPORTED_TARGET libssh2)
            endif()
        endif()
        if(TARGET Libssh2::libssh2)
            set(LIBSSH2_TARGET_LIBSSH2 ON)
        elseif(TARGET PkgConfig::LIBSSH2)
            set(LIBSSH2_TARGET_LIBSSH2 ON)
        else()
            set(LIBSSH2_TARGET_LIBSSH2 OFF)
        endif()

        if(FALCON_ENABLE_STORAGE_SFTP AND LIBSSH2_TARGET_LIBSSH2)
            target_sources(falcon_storage PRIVATE plugins/sftp/sftp_browser.cpp)
            if(TARGET Libssh2::libssh2)
                target_link_libraries(falcon_storage PRIVATE Libssh2::libssh2)
            else()
                target_link_libraries(falcon_storage PRIVATE PkgConfig::LIBSSH2)
            endif()
            target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_SFTP)
            set(FALCON_PACKAGE_NEEDS_LIBSSH2 ON CACHE INTERNAL "consumer needs libssh2" FORCE)
        elseif(FALCON_ENABLE_STORAGE_SFTP)
            message(WARNING "SFTP browser requires libssh2; disabling FALCON_ENABLE_STORAGE_SFTP")
            set(FALCON_ENABLE_STORAGE_SFTP OFF CACHE BOOL "Enable SFTP resource browser" FORCE)
        endif()

        # SMB browser（libsmb2：上游/vcpkg 只装 libsmb2.pc + FindSMB2
        # 模块，无 config target——pkg-config 探测为主，FindSMB2 模块
        # 兜底覆盖 vcpkg Windows 无 pkg-config 形态；两者产出统一挂到
        # 自建 FalconSmb2::libsmb2 imported target，导出闭包引用名确定
        # 不随探测路径漂移）。PRIVATE 依赖但静态布局仍进导出闭包——
        # 消费方由 FalconConfig 经 FALCON_PACKAGE_NEEDS_LIBSMB2 以同名重建
        set(LIBSMB2_INCLUDE_DIR "")
        set(LIBSMB2_LIBRARY "")
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(LIBSMB2_PC QUIET libsmb2)
            if(LIBSMB2_PC_FOUND)
                set(LIBSMB2_INCLUDE_DIR "${LIBSMB2_PC_INCLUDE_DIRS}")
                set(LIBSMB2_LIBRARY ${LIBSMB2_PC_LIBRARIES})
            endif()
        endif()
        if(NOT LIBSMB2_PC_FOUND)
            find_package(smb2 QUIET)  # 模块模式：SMB2_INCLUDE_DIR/SMB2_LIBRARY
            if(SMB2_FOUND)
                set(LIBSMB2_INCLUDE_DIR "${SMB2_INCLUDE_DIR}")
                set(LIBSMB2_LIBRARY "${SMB2_LIBRARY}")
            endif()
        endif()

        set(LIBSMB2_TARGET_LIBSMB2 OFF)
        if(LIBSMB2_LIBRARY)
            if(NOT TARGET FalconSmb2::libsmb2)
                add_library(FalconSmb2::libsmb2 UNKNOWN IMPORTED)
                # Windows 上 vcpkg 的模块模式回的是 "C:/.../smb2.lib" 全路径，
                # 旧判据 "^/" 只认 POSIX 绝对路径，会掉进 find_library 分支
                # 得到 ...-NOTFOUND（缺 pkg-config 的新树必然踩到）。
                if(IS_ABSOLUTE "${LIBSMB2_LIBRARY}")
                    set_target_properties(FalconSmb2::libsmb2 PROPERTIES
                        IMPORTED_LOCATION "${LIBSMB2_LIBRARY}")
                else()
                    find_library(FALCON_SMB2_LIB_PATH NAMES ${LIBSMB2_LIBRARY})
                    set_target_properties(FalconSmb2::libsmb2 PROPERTIES
                        IMPORTED_LOCATION "${FALCON_SMB2_LIB_PATH}")
                endif()
                if(LIBSMB2_INCLUDE_DIR)
                    set_target_properties(FalconSmb2::libsmb2 PROPERTIES
                        INTERFACE_INCLUDE_DIRECTORIES "${LIBSMB2_INCLUDE_DIR}")
                endif()
            endif()
            set(LIBSMB2_TARGET_LIBSMB2 ON)
        endif()

        if(FALCON_ENABLE_STORAGE_SMB AND LIBSMB2_TARGET_LIBSMB2)
            target_sources(falcon_storage PRIVATE plugins/smb/smb_browser.cpp)
            target_link_libraries(falcon_storage PRIVATE FalconSmb2::libsmb2)
            target_compile_definitions(falcon_storage PRIVATE FALCON_ENABLE_STORAGE_SMB)
            set(FALCON_PACKAGE_NEEDS_LIBSMB2 ON CACHE INTERNAL "consumer needs libsmb2" FORCE)
        elseif(FALCON_ENABLE_STORAGE_SMB)
            message(WARNING "SMB browser requires libsmb2; disabling FALCON_ENABLE_STORAGE_SMB")
            set(FALCON_ENABLE_STORAGE_SMB OFF CACHE BOOL "Enable SMB resource browser" FORCE)
        endif()
    endif()
endif()

# ============================================================================
# Installation rules
# ============================================================================

include(GNUInstallDirs)

install(TARGETS falcon_storage
    EXPORT ${FALCON_STORAGE_EXPORT_SET}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

install(DIRECTORY include/falcon
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING PATTERN "*.hpp"
)

# 独立形态专属：每包 Config（monorepo 树内根目录负责 FalconConfig）
if(FALCON_STORAGE_STANDALONE)
    # 消费侧闭包打标：与上方链接点同条件（target 存在性，非 FOUND 布尔
    # ——构建侧要求 targets 齐备才链接，导出闭包只在链接时才引用它们）。
    # 三个标记全由 target 存在性派生，零二次判定
    set(FALCON_STORAGE_PACKAGE_NEEDS_CURL OFF)
    if(TARGET CURL::libcurl)
        set(FALCON_STORAGE_PACKAGE_NEEDS_CURL ON)
    endif()
    set(FALCON_STORAGE_PACKAGE_NEEDS_NLOHMANN_JSON OFF)
    if(TARGET nlohmann_json::nlohmann_json)
        set(FALCON_STORAGE_PACKAGE_NEEDS_NLOHMANN_JSON ON)
    endif()
    set(FALCON_STORAGE_PACKAGE_NEEDS_OPENSSL OFF)
    if(TARGET OpenSSL::Crypto AND FALCON_STORAGE_CRYPTO_PROVIDERS)
        set(FALCON_STORAGE_PACKAGE_NEEDS_OPENSSL ON)
    endif()

    include(CMakePackageConfigHelpers)
    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/FalconStorageConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/FalconStorageConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconStorage
    )
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/FalconStorageConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(EXPORT FalconStorageTargets
        FILE FalconStorageTargets.cmake
        NAMESPACE Falcon::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconStorage
    )
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/FalconStorageConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/FalconStorageConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconStorage
    )
endif()

# ============================================================================
# Tests
# ============================================================================

if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
