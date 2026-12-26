cmake_minimum_required(VERSION 3.15)

project(libfalcon-protocols
    VERSION 0.1.0
    DESCRIPTION "Falcon protocol handlers library"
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
# 库对象必须位置无关，且本包把 OBJECT 库（falcon_plugin_http /
# falcon_builtin_protocol_handlers）、静态插件库（ftp/bt/sftp/webdav）
# 与 vendored libmetalink（STATIC）折叠进 falcon_protocols——x86-64
# 共享库要求全部成员 PIC，本变量在一切 add_library 之前设置并被子目录
# （plugins/ 与 third_party/libmetalink）继承
# ============================================================================
if(BUILD_SHARED_LIBS)
    set(CMAKE_POSITION_INDEPENDENT_CODE ON)
endif()

# ============================================================================
# Export set anchor（先于一切 install/add_subdirectory 计算）
#
# monorepo 树内（根已建 falcon_core）沿用 FalconTargets 单体导出（#12
# 消费路径零变化）；独立 configure（vcpkg 端口形态，本包为顶层 project）
# 自带 FalconProtocolsTargets 每包导出集。判定锚 = TARGET falcon_core
# （根必然已建该目标，端口树内必然没有——不引入第二个真值来源）。
# 插件与 vendored libmetalink 的 install 同随此锚分支——一个目标不能
# 同时进两个导出集
# ============================================================================

if(TARGET falcon_core)
    set(FALCON_PROTOCOLS_EXPORT_SET FalconTargets)
    set(FALCON_PROTOCOLS_STANDALONE OFF)
else()
    set(FALCON_PROTOCOLS_EXPORT_SET FalconProtocolsTargets)
    set(FALCON_PROTOCOLS_STANDALONE ON)
endif()

# ============================================================================
# 独立 configure 自足块（vcpkg 端口形态）
#
# monorepo 树内根已做过全部 find_package，整块跳过（零行为变化）；
# 独立形态下补齐本包消费的 finder 与上游包。option 只在未定义时兜底
# （与根 CMakeLists 的 option 同值）——定义权留根目录，避免两处描述
# 漂移。libssh2/miniupnpc/natpmp/libtorrent/expat 的查找在下方插件块
# 或 vendored 子目录内自带（目录作用域内执行），无需在此重复
# ============================================================================

if(NOT DEFINED FALCON_ENABLE_HTTP)
    set(FALCON_ENABLE_HTTP ON)
endif()
if(NOT DEFINED FALCON_ENABLE_FTP)
    set(FALCON_ENABLE_FTP ON)
endif()
if(NOT DEFINED FALCON_ENABLE_BITTORRENT)
    set(FALCON_ENABLE_BITTORRENT ON)
endif()
if(NOT DEFINED FALCON_ENABLE_SFTP)
    set(FALCON_ENABLE_SFTP ON)
endif()
if(NOT DEFINED FALCON_ENABLE_WEBDAV)
    set(FALCON_ENABLE_WEBDAV ON)
endif()
if(NOT DEFINED FALCON_ENABLE_METALINK)
    set(FALCON_ENABLE_METALINK ON)
endif()
if(NOT DEFINED FALCON_ENABLE_THUNDER)
    set(FALCON_ENABLE_THUNDER OFF)
endif()
if(NOT DEFINED FALCON_ENABLE_QQDL)
    set(FALCON_ENABLE_QQDL OFF)
endif()
if(NOT DEFINED FALCON_ENABLE_FLASHGET)
    set(FALCON_ENABLE_FLASHGET OFF)
endif()
if(NOT DEFINED FALCON_ENABLE_ED2K)
    set(FALCON_ENABLE_ED2K OFF)
endif()
if(NOT DEFINED FALCON_ENABLE_HLS)
    set(FALCON_ENABLE_HLS OFF)
endif()
if(NOT DEFINED FALCON_ENABLE_FAILURE_INJECTION)
    set(FALCON_ENABLE_FAILURE_INJECTION OFF)
endif()
add_library(falcon_protocols
    src/builtin_protocol_handlers.cpp
    src/segment_downloader.cpp
    src/incremental_download.cpp
    src/incremental_download_core.cpp
    src/file_hash.cpp
    src/host_api.cpp
    src/pull/segmented_puller.cpp
    src/pull/segmented_puller_shards.cpp
    src/pull/range_plan.cpp
    src/pull/transfer_planner.cpp
    src/http/stream_reader.cpp
    src/http/range_reader.cpp
)

add_library(Falcon::protocols ALIAS falcon_protocols)

# 导出名与文档/别名一致（Falcon::protocols），理由同 falcon_core
set_target_properties(falcon_protocols PROPERTIES EXPORT_NAME protocols)

target_include_directories(falcon_protocols
    PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:include>
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
)

target_compile_features(falcon_protocols PUBLIC cxx_std_17)
if(MSVC)
    # Public headers contain UTF-8 comments and require an explicit consumer
    # source encoding on MSVC.
    target_compile_options(falcon_protocols PUBLIC /utf-8)
endif()

# Prevent Windows.h from defining min/max macros
if(WIN32)
    target_compile_definitions(falcon_protocols PUBLIC NOMINMAX)
endif()

if(BUILD_SHARED_LIBS)
    # MSVC 共享库导出接线：FALCON_EXPORTS/FALCON_IMPORTS 宏全库零消费
    # （无任何 __declspec 接线），共享构建导出表为空 = 坏 DLL。CMake 在
    # MSVC 构建期枚举符号生成 .def 自动导出（非 MSVC 平台忽略此属性）
    set_target_properties(falcon_protocols PROPERTIES WINDOWS_EXPORT_ALL_SYMBOLS ON)
endif()

target_link_libraries(falcon_protocols
    PUBLIC
        falcon_core
)
# DLC-108b: protocols must not link Falcon::connects. The pairing/display
# helpers live in connects and are consumed by the daemon directly; keeping
# the edge here would make Falcon::download depend on the interconnect SDK
# transitively.

if(CURL_FOUND)
    target_link_libraries(falcon_protocols PUBLIC CURL::libcurl)
    # PUBLIC: the plugin headers guard their libcurl parts on this macro, so
    # every consumer TU must see the same definition as the library itself
    # (usage requirements reach subdirectories added later, so the plugins
    # below compile their real data plane rather than the stub).
    target_compile_definitions(falcon_protocols PUBLIC FALCON_USE_CURL)
endif()

# Support both OpenSSL_FOUND (modern) and OPENSSL_FOUND (legacy)
# When using vcpkg, the targets may not be available during the if() check
# but will be available when target_link_libraries is called
message(STATUS "OpenSSL_FOUND: ${OpenSSL_FOUND}, OPENSSL_FOUND: ${OPENSSL_FOUND}")
if(OpenSSL_FOUND)
    message(STATUS "Using OpenSSL_FOUND branch")
    target_link_libraries(falcon_protocols PUBLIC OpenSSL::Crypto OpenSSL::SSL)
    # PUBLIC：file_hash.hpp / incremental_download.hpp 等公共头按这些宏
    # 条件声明成员，消费方（tests/daemon/CLI）必须与库看到同一布局，
    # 否则 ODR 错位；测试同样借此启用 OpenSSL 路径（否则相关用例 skip）
    target_compile_definitions(falcon_protocols PUBLIC FALCON_USE_OPENSSL FALCON_ENABLE_OPENSSL)
elseif(OPENSSL_FOUND)
    message(STATUS "Using OPENSSL_FOUND branch")
    target_link_libraries(falcon_protocols PUBLIC OpenSSL::Crypto OpenSSL::SSL)
    target_compile_definitions(falcon_protocols PUBLIC FALCON_USE_OPENSSL FALCON_ENABLE_OPENSSL)
else()
    message(STATUS "OpenSSL not found, TLS support will be disabled")
endif()

# ============================================================================
# Protocol plugins
# ============================================================================

# HTTP/HTTPS plugin
if(FALCON_ENABLE_HTTP AND CURL_FOUND)
    add_subdirectory(plugins/http)
    target_sources(falcon_protocols PRIVATE
        $<TARGET_OBJECTS:falcon_plugin_http>
    )
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_HTTP_PLUGIN FALCON_ENABLE_HTTP)
elseif(FALCON_ENABLE_HTTP)
    message(WARNING "HTTP plugin requires libcurl; disabling FALCON_ENABLE_HTTP")
    set(FALCON_ENABLE_HTTP OFF CACHE BOOL "Enable HTTP/HTTPS plugin" FORCE)
endif()

# FTP plugin
if(FALCON_ENABLE_FTP AND CURL_FOUND)
    add_subdirectory(plugins/ftp)
    target_link_libraries(falcon_protocols PRIVATE falcon_plugin_ftp)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_FTP_PLUGIN)
elseif(FALCON_ENABLE_FTP)
    message(WARNING "FTP plugin requires libcurl; disabling FALCON_ENABLE_FTP")
    set(FALCON_ENABLE_FTP OFF CACHE BOOL "Enable FTP plugin" FORCE)
endif()

# BitTorrent plugin
if(FALCON_ENABLE_BITTORRENT AND OPENSSL_FOUND AND TARGET OpenSSL::Crypto AND TARGET OpenSSL::SSL)
    add_subdirectory(plugins/bittorrent)
    target_link_libraries(falcon_protocols PRIVATE falcon_plugin_bittorrent)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_BT_PLUGIN)
elseif(FALCON_ENABLE_BITTORRENT)
    message(WARNING "BitTorrent plugin requires OpenSSL; disabling FALCON_ENABLE_BITTORRENT")
    set(FALCON_ENABLE_BITTORRENT OFF CACHE BOOL "Enable BitTorrent plugin" FORCE)
endif()

# SFTP plugin（libssh2：vcpkg port 存在且轻量；libssh 不在 vcpkg 稳定面）
# CONFIG 查找命中 vcpkg 安装；pkg-config 兜底覆盖发行版自装形态
find_package(libssh2 CONFIG QUIET)
if(NOT TARGET Libssh2::libssh2)
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(LIBSSH2 QUIET IMPORTED_TARGET libssh2)
    endif()
endif()
if(TARGET Libssh2::libssh2)
    set(LIBSSH2_TARGET Libssh2::libssh2)
elseif(TARGET PkgConfig::LIBSSH2)
    set(LIBSSH2_TARGET PkgConfig::LIBSSH2)
endif()

if(FALCON_ENABLE_SFTP AND LIBSSH2_TARGET)
    add_subdirectory(plugins/sftp)
    target_link_libraries(falcon_protocols PRIVATE falcon_plugin_sftp)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_SFTP_PLUGIN)
    # 导出闭包引用 libssh2 的 imported target（vcpkg 形态为
    # libssh2::libssh2_static），消费方由 FalconConfig 重建；
    # 本目录的 imported target 根目录不可见，只能在这里判定
    set(FALCON_PACKAGE_NEEDS_LIBSSH2 ON CACHE INTERNAL "consumer needs libssh2" FORCE)
elseif(FALCON_ENABLE_SFTP)
    message(WARNING "SFTP plugin requires libssh2; disabling FALCON_ENABLE_SFTP")
    set(FALCON_ENABLE_SFTP OFF CACHE BOOL "Enable SFTP plugin" FORCE)
endif()

# WebDAV plugin（纯 libcurl 数据面：dav→http / davs→https scheme 重写，
# Basic/Digest 经 CURLOPT_HTTPAUTH(CURLAUTH_ANY) 按 401 挑战协商）
if(FALCON_ENABLE_WEBDAV AND CURL_FOUND)
    add_subdirectory(plugins/webdav)
    target_link_libraries(falcon_protocols PRIVATE falcon_plugin_webdav)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_WEBDAV_PLUGIN)
elseif(FALCON_ENABLE_WEBDAV)
    message(WARNING "WebDAV plugin requires libcurl; disabling FALCON_ENABLE_WEBDAV")
    set(FALCON_ENABLE_WEBDAV OFF CACHE BOOL "Enable WebDAV plugin" FORCE)
endif()

# Metalink protocol（vendored libmetalink 语义解析 + expat 格式预检）
if(FALCON_ENABLE_METALINK)
    # Metalink 文档语义解析交给 vendored libmetalink（aria2 同款，MIT）；
    # XML 格式预检（行列号错误）与字段映射在 metalink_handler.cpp
    # vendored 子目录的 install 导出集由本包注入（独立形态随
    # FalconProtocolsTargets；monorepo 树内维持 FalconTargets）
    set(FALCON_METALINK_EXPORT_SET ${FALCON_PROTOCOLS_EXPORT_SET})
    add_subdirectory(${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/libmetalink
                     ${CMAKE_BINARY_DIR}/third_party/libmetalink)
    target_sources(falcon_protocols PRIVATE
        plugins/metalink/metalink_handler.cpp
    )
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_METALINK_PLUGIN)
    # vendored libmetalink 随本导出集一起 install（third_party
    # CMakeLists 内 install(TARGETS ... EXPORT FalconTargets)）：
    # PRIVATE 静态链接在导出接口里是 $<LINK_ONLY:Falcon::libmetalink>，
    # 消费方经 FalconConfig 的 find_dependency(expat) 拿到 expat 目标
    target_link_libraries(falcon_protocols PRIVATE
        Metalink::libmetalink)
endif()



# Thunder protocol
if(FALCON_ENABLE_THUNDER)
    target_sources(falcon_protocols PRIVATE plugins/thunder/thunder_plugin.cpp)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_THUNDER_PLUGIN)
endif()

# QQDL protocol
if(FALCON_ENABLE_QQDL)
    target_sources(falcon_protocols PRIVATE plugins/qqdl/qqdl_plugin.cpp)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_QQDL_PLUGIN)
endif()

# FlashGet protocol
if(FALCON_ENABLE_FLASHGET)
    target_sources(falcon_protocols PRIVATE plugins/flashget/flashget_plugin.cpp)
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_FLASHGET_PLUGIN)
endif()

# ED2K protocol
if(FALCON_ENABLE_ED2K)
    target_sources(falcon_protocols PRIVATE
        plugins/ed2k/ed2k_plugin.cpp
        plugins/ed2k/ed2k_kad_client.cpp
        plugins/ed2k/ed2k_peer_client.cpp
        plugins/ed2k/ed2k_server_client.cpp
    )
    target_compile_definitions(falcon_protocols PRIVATE FALCON_ENABLE_ED2K_PLUGIN)
endif()

# HLS protocol
if(FALCON_ENABLE_HLS)
    target_sources(falcon_protocols PRIVATE
        plugins/hls/hls_plugin.cpp
        plugins/hls/hls_transfer_session.cpp
        plugins/dash/dash_manifest.cpp
        plugins/dash/mp4_mux.cpp
        plugins/dash/dash_transfer_session.cpp
        plugins/dash/dash_plugin.cpp
    )
    target_compile_definitions(falcon_protocols PRIVATE
        FALCON_ENABLE_HLS_PLUGIN
        FALCON_ENABLE_DASH_PLUGIN
    )
    if(NOT nlohmann_json_FOUND)
        target_compile_definitions(falcon_protocols PRIVATE FALCON_HLS_NO_JSON)
    endif()
endif()

# ============================================================================
# Installation rules
# ============================================================================

include(GNUInstallDirs)

install(TARGETS falcon_protocols
    EXPORT ${FALCON_PROTOCOLS_EXPORT_SET}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
    INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
)

# 独立形态专属：静态 PRIVATE 链接的插件随本导出集一起 install
# （PRIVATE 依赖经 $<LINK_ONLY> 传播进导出闭包——不装则消费方链接缺
# 目标）。monorepo 树内这些 install 由根目录负责，此分支跳过。
# HTTP 插件是 OBJECT 库（对象并入 falcon_protocols 归档），永不单独
# install；falcon_builtin_protocol_handlers 同为 OBJECT 库
if(FALCON_PROTOCOLS_STANDALONE)
    foreach(_plugin falcon_plugin_ftp falcon_plugin_sftp
                    falcon_plugin_webdav falcon_plugin_bittorrent)
        if(TARGET ${_plugin})
            install(TARGETS ${_plugin}
                EXPORT ${FALCON_PROTOCOLS_EXPORT_SET}
                LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
                ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
                RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
                INCLUDES DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
            )
        endif()
    endforeach()
endif()

# include/ 下的 BT 转发 shim（plugins/bittorrent 两枚）用相对路径指回构建树
# 源码，安装前缀下悬空，排除安装；真实头文件由下方 install(FILES) 装到
# 同一公共路径。不能靠「先装 shim 再覆盖」：file(INSTALL) 按时间戳判
# up-to-date，git 检出的源文件 mtime 全同，后装的覆盖会被跳过
install(DIRECTORY include/falcon
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    FILES_MATCHING
        REGEX "/[^/]*\\.hpp$"
        REGEX "/plugins/bittorrent" EXCLUDE
)

# BT 插件公共头安装（bittorrent_plugin.hpp quote-include 同目录的
# dht_node/pex_protocol，必须同装）。构建树不受影响（消费者仍经 include/
# 的 shim 解析）
if(TARGET falcon_plugin_bittorrent)
    install(FILES
        plugins/bittorrent/bittorrent_plugin.hpp
        plugins/bittorrent/dht_node.hpp
        plugins/bittorrent/pex_protocol.hpp
        plugins/bittorrent/bencode.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/falcon/plugins/bittorrent
    )
endif()

# 独立形态专属：每包 Config（monorepo 树内根目录负责 FalconConfig）
if(FALCON_PROTOCOLS_STANDALONE)
    # 消费侧闭包打标：与上方链接点同条件（target 存在性，非 FOUND 布尔
    # ——构建侧要求 targets 齐备才链接，导出闭包只在链接时才引用它们）。
    # LIBTORRENT/MINIUPNPC/NATPMP/LIBSSH2 复用链接点已写入的 CACHE
    # INTERNAL 标记（单一事实源），此处零二次判定
    set(FALCON_PROTOCOLS_PACKAGE_NEEDS_SPDLOG OFF)
    if(TARGET spdlog::spdlog)
        set(FALCON_PROTOCOLS_PACKAGE_NEEDS_SPDLOG ON)
    endif()
    set(FALCON_PROTOCOLS_PACKAGE_NEEDS_NLOHMANN_JSON OFF)
    if(TARGET nlohmann_json::nlohmann_json)
        set(FALCON_PROTOCOLS_PACKAGE_NEEDS_NLOHMANN_JSON ON)
    endif()
    set(FALCON_PROTOCOLS_PACKAGE_NEEDS_CURL OFF)
    if(TARGET CURL::libcurl)
        set(FALCON_PROTOCOLS_PACKAGE_NEEDS_CURL ON)
    endif()
    set(FALCON_PROTOCOLS_PACKAGE_NEEDS_OPENSSL OFF)
    if(TARGET OpenSSL::Crypto AND TARGET OpenSSL::SSL)
        set(FALCON_PROTOCOLS_PACKAGE_NEEDS_OPENSSL ON)
    endif()
    set(FALCON_PROTOCOLS_PACKAGE_NEEDS_EXPAT OFF)
    if(TARGET libmetalink)
        set(FALCON_PROTOCOLS_PACKAGE_NEEDS_EXPAT ON)
    endif()

    include(CMakePackageConfigHelpers)
    configure_package_config_file(
        ${CMAKE_CURRENT_SOURCE_DIR}/cmake/FalconProtocolsConfig.cmake.in
        ${CMAKE_CURRENT_BINARY_DIR}/FalconProtocolsConfig.cmake
        INSTALL_DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconProtocols
    )
    write_basic_package_version_file(
        ${CMAKE_CURRENT_BINARY_DIR}/FalconProtocolsConfigVersion.cmake
        VERSION ${PROJECT_VERSION}
        COMPATIBILITY SameMajorVersion
    )
    install(EXPORT FalconProtocolsTargets
        FILE FalconProtocolsTargets.cmake
        NAMESPACE Falcon::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconProtocols
    )
    install(FILES
        ${CMAKE_CURRENT_BINARY_DIR}/FalconProtocolsConfig.cmake
        ${CMAKE_CURRENT_BINARY_DIR}/FalconProtocolsConfigVersion.cmake
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/FalconProtocols
    )
endif()

# ============================================================================
# Tests
# ============================================================================

if(FALCON_BUILD_TESTS)
    add_subdirectory(tests)
endif()
