cmake_minimum_required(VERSION 3.16)
project(falcon-desktop VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# macOS 特定设置
if(APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
endif()

# Windows 特定设置(见下方 add_executable 之后的 WIN32_EXECUTABLE 修正)

# 修复 vcpkg freetype BZip2 依赖问题
# freetype 引用了 BZip2::BZip2 但 vcpkg bzip2 没有提供该目标
# 必须在 find_package(Qt6) 之前设置，因为 Qt6 依赖 harfbuzz -> freetype -> bzip2
if(NOT TARGET BZip2::BZip2)
  if(EXISTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib/libbz2.a")
    # 手动创建 BZip2::BZip2 目标
    add_library(BZip2::BZip2 STATIC IMPORTED GLOBAL)
    set_target_properties(BZip2::BZip2 PROPERTIES
      IMPORTED_LOCATION "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib/libbz2.a"
      INTERFACE_INCLUDE_DIRECTORIES "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include"
    )
  endif()
endif()

# 查找 Qt6(Svg 为 REQUIRED:内嵌 SVG 图标系统经 QSvgRenderer 渲染,
# 缺依赖在 configure 期报错好过运行时图标全空)
find_package(Qt6 REQUIRED COMPONENTS Core Widgets Network Concurrent Svg Multimedia)
find_package(Qt6Keychain REQUIRED CONFIG)
find_package(Qt6 OPTIONAL_COMPONENTS LinguistTools)

set(_falcon_external_qt FALSE)
if(WIN32 AND DEFINED VCPKG_INSTALLED_DIR AND DEFINED Qt6_DIR AND
   NOT Qt6_DIR MATCHES "^${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/")
  set(_falcon_external_qt TRUE)
endif()

# libarchive (optional, BSD-2-Clause): archive extraction and in-archive
# listing for completed downloads (zip/7z/tar/tar.gz/rar5-read).
# Missing dependency is fine: the app builds and just hides the
# extraction entries (runtime gate = ArchiveExtractor::available()).
list(APPEND CMAKE_MODULE_PATH ${CMAKE_CURRENT_SOURCE_DIR}/../../cmake)
find_package(LibArchive QUIET)
if(LibArchive_FOUND)
    message(STATUS "Found LibArchive: archive extraction enabled")
endif()

# 设置输出目录
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# 源文件
set(SOURCES
    src/main.cpp
    src/main_window.cpp
    src/main_window_pages.cpp
    src/main_window_runtime.cpp
    src/main_window_settings.cpp
    src/services/autostart.cpp
    src/platform/file_manager_entry.hpp
    src/widgets/top_bar.cpp
    src/widgets/status_bar.cpp
    src/widgets/speed_float_widget.cpp
    src/widgets/task_table_widget.cpp
    src/widgets/proto_page.cpp
    src/widgets/toast_host.cpp
    src/widgets/tray_status.cpp
    src/widgets/tray_menu.cpp
    src/navigation/sidebar.cpp
    src/pages/download_page.cpp
    src/pages/download_page_selection.cpp
    src/pages/upload_page.cpp
    src/pages/library_page.cpp
    src/pages/my_library_page.cpp
    src/pages/communication_pages.cpp
    src/pages/lan_resources_page.cpp
    src/services/nearby_browser.cpp
    src/pages/download_page_actions.cpp
    src/pages/download_page_grid.cpp
    src/pages/download_stats_page.cpp
    src/pages/cloud_page.cpp
    src/pages/cloud_page_aux.cpp
    src/pages/discovery_page.cpp
    src/pages/trash_page.cpp
    src/pages/settings_page.cpp
    src/pages/settings_page_fields.cpp
    src/pages/settings_page_sections.cpp
    src/pages/settings_page_search_engines.cpp
    src/pages/settings_page_diagnostics.cpp
    src/pages/settings_page_ai_mcp.cpp
    src/pages/device_pages.cpp
    src/pages/social_pages.cpp
    src/pages/share_records_page.cpp
    src/dialogs/add_download_dialog.cpp
    src/dialogs/device_picker_dialog.cpp
    src/dialogs/search_engine_dialog.cpp
    src/dialogs/flow_dialogs.cpp
    src/dialogs/task_detail_dialog.cpp
    src/dialogs/link_favorites_dialog.cpp
    src/dialogs/file_preview.cpp
    src/dialogs/plugin_permission_dialog.cpp
    src/dialogs/nas_tasks_dialog.cpp
    src/utils/deep_link.cpp
    src/utils/tray_exit_dialog.cpp
    src/utils/clipboard_monitor.cpp
    src/utils/theme_manager.cpp
    src/utils/single_instance.cpp
    src/utils/qr_code.cpp
    # vendored quirc（QR 解码，UI-SEND-007；ISC，见 utils/quirc/README.md）
    src/utils/quirc/quirc.c
    src/utils/quirc/identify.c
    src/utils/quirc/decode.c
    src/utils/quirc/version_db.c
    src/services/storage_service.cpp
    src/services/search_service.cpp
    src/services/global_search_service.cpp
    src/services/download_backend.cpp
    src/services/download_service.cpp
    src/services/diagnostics_store.cpp
    src/services/diagnostics_uploader.cpp
    src/services/localsend_transfer_service.cpp
    src/services/download_request_service.cpp
    src/services/download_request_options.cpp
    src/services/download_queue_policy.cpp
    src/services/device_transfer_service.cpp
    src/services/update_checker.cpp
    src/services/account_client.cpp
    src/services/group_key_crypto.cpp
    src/services/secure_secret_store.cpp
    src/services/group_key_service.cpp
    src/services/market_install_service.cpp
    src/services/nas_claim_signer.cpp
    src/services/nas_task_client.cpp
    src/services/friend_transfer.cpp
    src/ipc/http_server.cpp
)

if(WIN32)
    list(APPEND SOURCES src/platform/windows/file_manager_entry.cpp)
else()
    list(APPEND SOURCES src/platform/portable/file_manager_entry.cpp)
endif()

# 设备传输与同步服务是生产程序和多组回归测试共用的实现。
# 单独编译为内部库，避免每个测试目标重新编译同一批 QObject/存储代码。
add_library(falcon_desktop_sync_services STATIC
    src/services/file_transfer.cpp
    src/services/file_transfer.hpp
    src/services/local_store.cpp
    src/services/local_store.hpp
    src/services/lan_resource_policy.cpp
    src/services/lan_resource_policy.hpp
    src/services/local_store_social.cpp
    src/services/clipboard_sync.cpp
    src/services/clipboard_sync.hpp
    src/services/task_history_sync.cpp
    src/services/task_history_sync.hpp
    src/services/dictionary_sync.cpp
    src/services/dictionary_sync.hpp
    src/services/phrase_sync.cpp
    src/services/phrase_sync.hpp
)
set_target_properties(falcon_desktop_sync_services PROPERTIES AUTOMOC ON)
target_include_directories(falcon_desktop_sync_services PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(falcon_desktop_sync_services PUBLIC
    Qt6::Core
    Qt6::Gui
    Qt6::Network
)
target_compile_features(falcon_desktop_sync_services PUBLIC cxx_std_17)

# 页面、对话框与多个小型测试目标共享这些基础实现。
add_library(falcon_desktop_ui_utilities STATIC
    src/utils/elevation.cpp
    src/utils/elevation.hpp
    src/utils/status_style.cpp
    src/utils/status_style.hpp
    src/utils/icon_utils.cpp
    src/utils/icon_utils.hpp
    src/utils/url_detector.cpp
    src/utils/url_detector.hpp
)
target_include_directories(falcon_desktop_ui_utilities PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
target_link_libraries(falcon_desktop_ui_utilities PUBLIC
    Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Svg Falcon::drives)
target_compile_features(falcon_desktop_ui_utilities PUBLIC cxx_std_17)

# 解压实现由应用与测试共用，可选 libarchive 能力在此统一配置。
add_library(falcon_desktop_archive_services STATIC
    src/services/archive_extract.cpp
    src/services/archive_extract.hpp
    src/services/extraction_service.cpp
    src/services/extraction_service.hpp
)
set_target_properties(falcon_desktop_archive_services PROPERTIES AUTOMOC ON)
target_include_directories(falcon_desktop_archive_services PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(falcon_desktop_archive_services PUBLIC
    Qt6::Core Qt6::Concurrent)
target_compile_features(falcon_desktop_archive_services PUBLIC cxx_std_17)
if(LibArchive_FOUND)
    target_compile_definitions(falcon_desktop_archive_services PRIVATE
        FALCON_DESKTOP_HAVE_LIBARCHIVE)
    target_link_libraries(falcon_desktop_archive_services PUBLIC LibArchive::LibArchive)
endif()

# 纯领域服务在生产程序与隔离单测间共享同一编译目标。
add_library(falcon_desktop_common_services STATIC
    src/services/search_engine_catalog.cpp
    src/services/search_engine_catalog.hpp
    src/services/resource_site_policy.cpp
    src/services/resource_site_policy.hpp
    src/services/completed_file_policy.cpp
    src/services/completed_file_policy.hpp
    src/services/settings_navigation_policy.cpp
    src/services/settings_navigation_policy.hpp
    src/services/about_version_policy.cpp
    src/services/about_version_policy.hpp
    src/services/mcp_template_policy.cpp
    src/services/mcp_template_policy.hpp
    src/services/tray_badge_policy.cpp
    src/services/tray_badge_policy.hpp
    src/services/upload_empty_policy.cpp
    src/services/upload_empty_policy.hpp
    src/services/linux_tray_exit_policy.cpp
    src/services/linux_tray_exit_policy.hpp
    src/services/nas_console_policy.cpp
    src/services/nas_console_policy.hpp
    src/services/download_dialog_policy.cpp
    src/services/download_dialog_policy.hpp
    src/services/visual_spec_policy.cpp
    src/services/visual_spec_policy.hpp
    src/services/task_order.cpp
    src/services/task_order.hpp
)
target_include_directories(falcon_desktop_common_services PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_link_libraries(falcon_desktop_common_services PUBLIC
    Falcon::core nlohmann_json::nlohmann_json)
target_compile_features(falcon_desktop_common_services PUBLIC cxx_std_17)

target_sources(falcon_desktop_ui_utilities PRIVATE
    src/widgets/proto_widgets.cpp
    src/widgets/proto_widgets.hpp)

# 头文件
set(HEADERS
    src/main_window.hpp
    src/widgets/top_bar.hpp
    src/widgets/status_bar.hpp
    src/widgets/speed_float_widget.hpp
    src/widgets/task_table_widget.hpp
    src/widgets/proto_page.hpp
    src/widgets/tray_status.hpp
    src/widgets/tray_menu.hpp
    src/navigation/sidebar.hpp
    src/pages/download_page.hpp
    src/pages/upload_page.hpp
    src/pages/library_page.hpp
    src/pages/communication_pages.hpp
    src/pages/lan_resources_page.hpp
    src/services/nearby_browser.hpp
    src/services/lan_resource_policy.hpp
    src/widgets/ui_components.hpp
    src/widgets/mcp_config_preview.hpp
    src/utils/ui_fonts.hpp
    src/pages/cloud_page.hpp
    src/pages/discovery_page.hpp
    src/pages/trash_page.hpp
    src/pages/settings_page.hpp
    src/pages/device_pages.hpp
    src/pages/social_pages.hpp
    src/dialogs/add_download_dialog.hpp
    src/dialogs/search_engine_dialog.hpp
    src/dialogs/flow_dialogs.hpp
    src/dialogs/link_favorites_dialog.hpp
    src/dialogs/file_preview.hpp
    src/utils/deep_link.hpp
    src/utils/tray_exit_dialog.hpp
    src/utils/clipboard_monitor.hpp
    src/utils/theme_manager.hpp
    src/utils/theme_tokens.hpp
    src/services/storage_service.hpp
    src/services/search_service.hpp
    src/services/global_search_service.hpp
    src/services/download_backend.hpp
    src/services/download_service.hpp
    src/services/download_request_service.hpp
    src/services/device_transfer_service.hpp
    src/services/device_transfer_types.hpp
    src/services/update_checker.hpp
    src/services/account_client.hpp
    src/ipc/http_server.hpp
)

# UI 文件（如果使用 Qt Designer）
set(UI_FILES
    # 暂时手动编码，不使用 .ui 文件
)

# 资源文件
set(RESOURCES
    resources.qrc
)

# Windows 资源文件（图标、版本信息）。RC 语言在顶层 CMakeLists 的 WIN32
# 分支 enable_language(RC)——未启用时 .rc 被静默忽略（nightly 零资源段教训）
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/windows/app.rc")
  list(APPEND SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/resources/windows/app.rc")
endif()

# 创建可执行文件(resources.qrc 进 sources 由 AUTORCC 编入——资源必须在
# add_executable 之后再挂:此前 qt_add_resources 在此之前调用是无效调用,
# 资源从未进过二进制,运行时 QSS/图标读取全部落空)
set(_falcon_saved_vcpkg_applocal_deps "${VCPKG_APPLOCAL_DEPS}")
if(_falcon_external_qt)
  # vcpkg's automatic scan resolves Qt imports to its own Qt build even when
  # this executable was linked against a separate Qt installation.
  set(VCPKG_APPLOCAL_DEPS OFF)
endif()
add_executable(falcon-desktop ${SOURCES} ${HEADERS} ${UI_FILES} ${RESOURCES})
execute_process(
  COMMAND git rev-parse --short=12 HEAD
  WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
  OUTPUT_VARIABLE FALCON_BUILD_COMMIT
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET)

# MACAPP-001/002: a real .app bundle with the Falcon icon and a version that
# is generated (git describe + short commit), never a hand-written constant.
if(APPLE)
    execute_process(
        COMMAND git describe --tags --always
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE FALCON_BUNDLE_VERSION
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    if(NOT FALCON_BUNDLE_VERSION)
        set(FALCON_BUNDLE_VERSION "${PROJECT_VERSION}")
    endif()
    set(FALCON_ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/resources/macos/falcon.icns")
    set_source_files_properties("${FALCON_ICON_FILE}"
        PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    target_sources(falcon-desktop PRIVATE "${FALCON_ICON_FILE}")
    set_target_properties(falcon-desktop PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_ICON_FILE falcon.icns
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${FALCON_BUNDLE_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${FALCON_BUILD_COMMIT}"
    )
endif()
if(FALCON_BUILD_COMMIT)
  target_compile_definitions(falcon-desktop PRIVATE
    FALCON_BUILD_COMMIT="${FALCON_BUILD_COMMIT}"
  )
endif()
string(TIMESTAMP FALCON_BUILD_DATE "%Y-%m-%d" UTC)
target_compile_definitions(falcon-desktop PRIVATE
  FALCON_BUILD_DATE="${FALCON_BUILD_DATE}"
)
if(_falcon_external_qt)
  set(VCPKG_APPLOCAL_DEPS "${_falcon_saved_vcpkg_applocal_deps}")
endif()

# Windows GUI 子系统(启动不弹控制台终端)。此前顶部 set(WIN32_EXECUTABLE
# TRUE) 的变量名是错的——CMake 读取的变量是 CMAKE_WIN32_EXECUTABLE,
# 普通变量 WIN32_EXECUTABLE(与 target 属性同名)从不被读取,exe 一直以
# CONSOLE 子系统链接,启动先弹终端再出 GUI(nightly PE Subsystem=3 实证)。
# 置 target 属性后 Qt6::Core 自动挂接 Qt6::QtMain 完成 main→WinMain 转发。
# 沙盒 falcon-ui-sandbox 是开发工具,保留控制台打印截图路径,不置此属性。
if(WIN32)
  set_target_properties(falcon-desktop PROPERTIES WIN32_EXECUTABLE TRUE)
endif()

# Translations (optional; requires Qt Linguist Tools)
set(TRANSLATION_TS_FILES
    ${CMAKE_CURRENT_SOURCE_DIR}/i18n/falcon_desktop_zh_CN.ts
)
if (Qt6LinguistTools_FOUND)
    qt_add_translations(falcon-desktop TS_FILES ${TRANSLATION_TS_FILES})
endif()

# 包含目录
target_include_directories(falcon-desktop PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# 链接库
target_link_libraries(falcon-desktop PRIVATE
    falcon_desktop_common_services
    falcon_desktop_ui_utilities
    falcon_desktop_archive_services
    falcon_desktop_sync_services
    Falcon::connects
    Qt6::Core
    Qt6::Widgets
    Qt6::Network
    Qt6::Concurrent
    Qt6::Svg
    Qt6::Multimedia
    Falcon::download
    Falcon::core
    Falcon::protocols
    OpenSSL::Crypto
    Qt6Keychain::Qt6Keychain
    Falcon::storage
    Falcon::drives
    falcon_task_files
)

# macOS/Windows 静态 Qt 的 Multimedia FFmpeg 插件被静态链接进 exe（插件
# 注册机制），它把 ffmpeg 依赖以裸库名（-lavformat / avformat.lib）导出、
# 不带路径；vcpkg 装的静态 ffmpeg 在 installed <triplet>/lib 里，但该目录
# 不在裸名搜索路径上 → CI macos 实证 `ld: library 'avformat' not found`
# （ubuntu 不中招：apt Qt 的插件运行时加载，不进链接行）。把 vcpkg
# installed lib 目录挂进本 target 的链接搜索路径即可解析裸名。
if(DEFINED VCPKG_INSTALLED_DIR)
    target_link_directories(falcon-desktop PRIVATE
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib"
    )
endif()

# daemon RPC 后端（JSON-RPC 客户端 + aria2 快照转换）。
# 快照服务层的基础类型（TaskSnapshot 等）定义在该库中，为硬依赖。
if(NOT TARGET falcon_daemon_rpc_client)
    message(FATAL_ERROR
        "falcon-desktop requires falcon_daemon_rpc_client (needs nlohmann_json + CURL). "
        "Keep FALCON_BUILD_DAEMON=ON or install the missing dependencies.")
endif()
target_link_libraries(falcon-desktop PRIVATE falcon_daemon_rpc_client falcon_task_files)
# settings_page_ai_mcp.cpp 读 daemon.json 需要 falcon::daemon::get_default_config_dir()，
# 符号在 libs/common 的 falcon_daemon_core（alias Falcon::daemon_core）里。
target_link_libraries(falcon-desktop PRIVATE Falcon::daemon_core)

if(WIN32)
  target_link_libraries(falcon-desktop PRIVATE dwmapi)
endif()

# 主窗口对象库（测试用）：除 main.cpp 外的全部应用源码编成静态库，供
# 「真 MainWindow」级回归测试（tests/ 的 falcon_desktop_feature_flags_tests
# 跨进程重启用例，F-FLAG-001）整窗链接。资源随库编入（AUTORCC），测试
# 二进制与主程序读同一份 QSS/图标，不再在测试里另列源文件清单。
# 必须早于 add_subdirectory(tests)：tests 在 configure 期就链接本 target。
if(FALCON_BUILD_TESTS)
    set(DESKTOP_WINDOW_SOURCES ${SOURCES})
    list(REMOVE_ITEM DESKTOP_WINDOW_SOURCES src/main.cpp)
    add_library(falcon_desktop_window_lib STATIC
        ${DESKTOP_WINDOW_SOURCES} ${HEADERS} ${RESOURCES})
    set_target_properties(falcon_desktop_window_lib PROPERTIES
        AUTOMOC ON
        AUTORCC ON
    )
    target_include_directories(falcon_desktop_window_lib PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    target_link_libraries(falcon_desktop_window_lib PUBLIC
        falcon_desktop_common_services
        falcon_desktop_ui_utilities
        falcon_desktop_archive_services
        falcon_desktop_sync_services
        Falcon::connects
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        Qt6::Multimedia
        Falcon::download
        Falcon::core
        Falcon::protocols
        Falcon::storage
        Falcon::drives
        falcon_task_files
        falcon_daemon_rpc_client
        Falcon::daemon_core
    )
    # 仅测试构建暴露 friend 测试入口；主程序不含
    target_compile_definitions(falcon_desktop_window_lib PRIVATE
        FALCON_DESKTOP_TESTING=1)
    target_compile_features(falcon_desktop_window_lib PRIVATE cxx_std_17)
endif()

# 后端层测试（纯 C++，无需 Qt；见 tests/CMakeLists.txt）
if(FALCON_BUILD_TESTS)
    if(_falcon_external_qt)
        # All desktop test executables share the bin directory with the app.
        # Keep vcpkg's Qt DLL scanner from overwriting the selected Qt after
        # the app has deployed its runtime there.
        set(_falcon_saved_vcpkg_applocal_deps "${VCPKG_APPLOCAL_DEPS}")
        set(VCPKG_APPLOCAL_DEPS OFF)
    endif()
    add_subdirectory(tests)
    if(_falcon_external_qt)
        set(VCPKG_APPLOCAL_DEPS "${_falcon_saved_vcpkg_applocal_deps}")
    endif()
endif()

# 离屏 UI 截图沙盒（默认 OFF，见 dev/ui_sandbox.cpp）：无显示环境下
# QT_QPA_PLATFORM=offscreen 渲染各页面并保存 png，供设计验收/视觉回归
option(FALCON_BUILD_UI_SANDBOX "Build offscreen UI screenshot sandbox" OFF)
if(FALCON_BUILD_UI_SANDBOX)
  set(SANDBOX_SOURCES ${SOURCES})
  list(REMOVE_ITEM SANDBOX_SOURCES src/main.cpp)
  # resources.qrc 进 sources 交给 AUTORCC(与主程序同源样式/图标;
  # qrc 已不引用构建产物 .qm,无 translations 构建顺序耦合)
  set(_falcon_saved_vcpkg_applocal_deps "${VCPKG_APPLOCAL_DEPS}")
  if(_falcon_external_qt)
    # As with falcon-desktop, prevent vcpkg's automatic scanner from copying
    # its Qt DLLs over the externally selected Qt runtime in the shared bin.
    set(VCPKG_APPLOCAL_DEPS OFF)
  endif()
  add_executable(falcon-ui-sandbox
      ${SANDBOX_SOURCES} ${HEADERS} dev/ui_sandbox.cpp dev/sandbox_previews.cpp ${RESOURCES})
  if(_falcon_external_qt)
    set(VCPKG_APPLOCAL_DEPS "${_falcon_saved_vcpkg_applocal_deps}")
  endif()
  target_include_directories(falcon-ui-sandbox PRIVATE
      ${CMAKE_CURRENT_SOURCE_DIR}/src)
  target_link_libraries(falcon-ui-sandbox PRIVATE
      falcon_desktop_common_services
      falcon_desktop_ui_utilities
      falcon_desktop_archive_services
      falcon_desktop_sync_services
      Falcon::connects
      Qt6::Core
      Qt6::Widgets
      Qt6::Network
      Qt6::Concurrent
      Qt6::Svg
      # file_preview.cpp uses QVideoFrame/QMediaPlayer unconditionally, so the
      # sandbox (same SOURCES as the main target) needs Multimedia too
      Qt6::Multimedia
      Falcon::download
      Falcon::core
      Falcon::protocols
      OpenSSL::Crypto
      Qt6Keychain::Qt6Keychain
      Falcon::storage
      Falcon::drives
      falcon_task_files
      falcon_daemon_rpc_client
      Falcon::daemon_core
  )
  if(WIN32)
    target_link_libraries(falcon-ui-sandbox PRIVATE dwmapi)
  endif()
endif()

# 安装目标（macOS 使用手动打包，跳过 install）
if(NOT APPLE)
  install(TARGETS falcon-desktop
      RUNTIME DESTINATION bin
      LIBRARY DESTINATION lib
      ARCHIVE DESTINATION lib
  )

  # Windows: 自动复制依赖 DLL
  if(WIN32)
    include(GNUInstallDirs)

    # 使用 windeployqt 自动复制 Qt DLL 和依赖
    find_program(WINDEPLOYQT_EXECUTABLE windeployqt HINTS ${Qt6_DIR}/../../../bin)

    if(WINDEPLOYQT_EXECUTABLE)
      # 构建后自动运行 windeployqt
      add_custom_command(TARGET falcon-desktop POST_BUILD
        COMMAND ${WINDEPLOYQT_EXECUTABLE}
          --force
          --no-translations
          --no-opengl-sw
          --no-system-d3d-compiler
          --dir $<TARGET_FILE_DIR:falcon-desktop>
          $<TARGET_FILE:falcon-desktop>
        COMMENT "Running windeployqt to copy Qt DLLs..."
      )
    else()
      message(WARNING "windeployqt not found. Qt DLLs will not be copied automatically.")
    endif()

    # 复制 vcpkg 的运行时 DLL
    if(DEFINED VCPKG_INSTALLED_DIR)
      # When Qt comes from a separate Qt installation (for example C:/Qt),
      # do not overwrite its Qt DLLs with vcpkg's Qt build. Mixing Qt patch
      # versions can make the app and plugins ABI-incompatible. Qt's own
      # deployment tool handles the selected Qt runtime; vcpkg supplies the
      # remaining third-party DLLs.
      # Select debug/bin for Debug builds and bin for other configurations;
      # copying release CRT dependencies beside a Debug executable can crash
      # during test discovery before any test code runs.
      add_custom_command(TARGET falcon-desktop POST_BUILD
        COMMAND ${CMAKE_COMMAND}
          "-DVCPKG_RUNTIME_BIN=$<IF:$<CONFIG:Debug>,${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/debug/bin,${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin>"
          "-DDESTINATION=$<TARGET_FILE_DIR:falcon-desktop>"
          "-DFALCON_EXTERNAL_QT=${_falcon_external_qt}"
          -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/copy_vcpkg_runtime.cmake"
        COMMENT "Copying vcpkg runtime DLLs..."
      )
      if(_falcon_external_qt)
        add_custom_command(TARGET falcon-desktop POST_BUILD
          COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "$<TARGET_FILE:Qt6Keychain::Qt6Keychain>"
            "$<TARGET_FILE_DIR:falcon-desktop>"
          COMMENT "Copying QtKeychain built against the selected Qt..."
        )
      endif()

      # 安装 release runtime DLLs without replacing an externally selected Qt.
      file(GLOB _falcon_vcpkg_runtime_dlls
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin/*.dll")
      if(_falcon_external_qt)
        list(FILTER _falcon_vcpkg_runtime_dlls EXCLUDE REGEX
          "[/\\\\](Qt6|qt6)[^/\\\\]*[.]dll$")
      endif()
      install(FILES ${_falcon_vcpkg_runtime_dlls}
        "$<TARGET_FILE:Qt6Keychain::Qt6Keychain>"
        DESTINATION bin)
    endif()
  endif()
endif()

# Linux 桌面集成（应用图标 + 启动器入口；hicolor PNG 由 assets/falcon.svg
# 渲染提交，尺寸 16..512）。AppImage nightly 亦从仓库同名路径取 256px 图标。
if(UNIX AND NOT APPLE)
  include(GNUInstallDirs)
  install(FILES resources/linux/falcon-desktop.desktop
      DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
  )
  install(DIRECTORY resources/linux/hicolor
      DESTINATION ${CMAKE_INSTALL_DATADIR}/icons
  )
endif()
