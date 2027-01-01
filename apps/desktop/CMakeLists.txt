cmake_minimum_required(VERSION 3.16)
include(${CMAKE_CURRENT_SOURCE_DIR}/../../cmake/FalconVersion.cmake)
project(falcon-desktop VERSION ${FALCON_PROJECT_VERSION} LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)

# macOS-specific settings
if(APPLE)
  set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "Minimum macOS version" FORCE)
endif()

# Windows-specific settings (see the WIN32_EXECUTABLE fix after add_executable below)

# Fix the vcpkg freetype BZip2 dependency issue
# freetype references BZip2::BZip2, but vcpkg bzip2 does not provide that target
# Must be set before find_package(Qt6), since Qt6 depends on harfbuzz -> freetype -> bzip2
if(NOT TARGET BZip2::BZip2)
  if(EXISTS "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib/libbz2.a")
    # Manually create the BZip2::BZip2 target
    add_library(BZip2::BZip2 STATIC IMPORTED GLOBAL)
    set_target_properties(BZip2::BZip2 PROPERTIES
      IMPORTED_LOCATION "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib/libbz2.a"
      INTERFACE_INCLUDE_DIRECTORIES "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/include"
    )
  endif()
endif()

# Find Qt6 (Svg is REQUIRED: the embedded SVG icon system renders via QSvgRenderer;
# failing at configure time is better than blank icons at runtime)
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

# Set output directories
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# Source files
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
    src/services/media_nfo.cpp
    src/services/media_nfo.hpp
    src/services/media_index.cpp
    src/services/media_index.hpp
    src/services/media_catalog.cpp
    src/services/media_catalog.hpp
    src/services/media_lookup.cpp
    src/services/media_lookup.hpp
    src/services/media_playback.cpp
    src/services/media_playback.hpp
    src/pages/my_library_page.cpp
    src/pages/cinema_page.hpp
    src/pages/cinema_page.cpp
    src/dialogs/media_details_dialog.hpp
    src/dialogs/media_details_dialog.cpp
    src/dialogs/media_settings_dialog.hpp
    src/dialogs/media_settings_dialog.cpp
    src/widgets/cinema_cover.hpp
    src/widgets/cinema_cover.cpp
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
    src/dialogs/batch_download_dialog.cpp
    src/dialogs/device_picker_dialog.cpp
    src/dialogs/search_engine_dialog.cpp
    src/dialogs/flow_dialogs.cpp
    src/dialogs/task_detail_dialog.cpp
    src/dialogs/connection_detail_dialog.cpp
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
    # Vendored quirc (QR decoding, UI-SEND-007; ISC, see utils/quirc/README.md)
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

# Device transfer and sync services are shared by the production app and several regression suites.
# Build them as an internal library so test targets do not recompile the same QObject/storage code.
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

# Pages, dialogs, and several small test targets share these base implementations.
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

# Extraction is shared by the app and tests; optional libarchive support is configured here.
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

# Pure domain services are shared between the production app and isolated unit tests via one target.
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

# Header files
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
    src/dialogs/batch_download_dialog.hpp
    src/dialogs/search_engine_dialog.hpp
    src/dialogs/flow_dialogs.hpp
    src/dialogs/link_favorites_dialog.hpp
    src/dialogs/connection_detail_dialog.hpp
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

# UI files (if Qt Designer is used)
set(UI_FILES
    # Currently hand-coded; no .ui files are used
)

# Resource files
set(RESOURCES
    resources.qrc
)

# Windows resource file (icon, version info). The RC language is enabled in the top-level
# CMakeLists WIN32 branch via enable_language(RC); otherwise .rc is silently ignored (nightly had an empty resource section)
if(WIN32 AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/resources/windows/app.rc")
  list(APPEND SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/resources/windows/app.rc")
endif()

# Create the executable (resources.qrc in sources is compiled by AUTORCC; resources must be
# attached after add_executable: calling qt_add_resources earlier was a no-op,
# resources never entered the binary, so QSS/icons failed to load at runtime)
set(_falcon_saved_vcpkg_applocal_deps "${VCPKG_APPLOCAL_DEPS}")
if(_falcon_external_qt)
  # vcpkg's automatic scan resolves Qt imports to its own Qt build even when
  # this executable was linked against a separate Qt installation.
  set(VCPKG_APPLOCAL_DEPS OFF)
endif()
add_executable(falcon-desktop ${SOURCES} ${HEADERS} ${UI_FILES} ${RESOURCES})

# Generate commit/date at build time (not configure time) so the About card
# always reflects the binary actually built, even after new commits.
set(FALCON_SOURCE_ROOT "${CMAKE_SOURCE_DIR}")
set(FALCON_BUILD_INFO_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(FALCON_BUILD_INFO_HEADER "${FALCON_BUILD_INFO_DIR}/falcon_build_info.hpp")
set(FALCON_BUILD_INFO_TMP "${FALCON_BUILD_INFO_DIR}/falcon_build_info.hpp.tmp")
set(FALCON_BUILD_INFO_SCRIPT "${CMAKE_CURRENT_BINARY_DIR}/generate_build_info.cmake")
configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/generate_build_info.cmake.in"
  "${FALCON_BUILD_INFO_SCRIPT}" @ONLY)
add_custom_target(falcon_build_info ALL
  COMMAND "${CMAKE_COMMAND}" -P "${FALCON_BUILD_INFO_SCRIPT}"
  BYPRODUCTS "${FALCON_BUILD_INFO_HEADER}"
  COMMENT "Generating Falcon build metadata"
  VERBATIM)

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
    execute_process(
        COMMAND git rev-parse --short=12 HEAD
        WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
        OUTPUT_VARIABLE FALCON_BUILD_COMMIT
        OUTPUT_STRIP_TRAILING_WHITESPACE
        ERROR_QUIET)
    set_target_properties(falcon-desktop PROPERTIES
        MACOSX_BUNDLE TRUE
        MACOSX_BUNDLE_ICON_FILE falcon.icns
        MACOSX_BUNDLE_SHORT_VERSION_STRING "${FALCON_BUNDLE_VERSION}"
        MACOSX_BUNDLE_BUNDLE_VERSION "${FALCON_BUILD_COMMIT}"
    )
endif()
target_include_directories(falcon-desktop PRIVATE "${FALCON_BUILD_INFO_DIR}")
add_dependencies(falcon-desktop falcon_build_info)
if(_falcon_external_qt)
  set(VCPKG_APPLOCAL_DEPS "${_falcon_saved_vcpkg_applocal_deps}")
endif()

# Windows GUI subsystem (no console window on launch). The earlier top-level set(WIN32_EXECUTABLE
# TRUE) used the wrong variable name: CMake reads CMAKE_WIN32_EXECUTABLE,
# while a plain WIN32_EXECUTABLE variable (same name as the target property) is never read, so the exe linked as
# CONSOLE and opened a terminal before the GUI (confirmed by nightly PE Subsystem=3).
# Setting the target property lets Qt6::Core attach Qt6::QtMain for main->WinMain forwarding.
# The falcon-ui-sandbox dev tool keeps the console to print screenshot paths and does not set this property.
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

# Include directories
target_include_directories(falcon-desktop PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)

# Link libraries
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

# On macOS/Windows, static Qt's Multimedia FFmpeg plugin is linked into the exe (plugin
# registration mechanism), exporting ffmpeg dependencies as bare library names (-lavformat / avformat.lib)
# without paths; vcpkg's static ffmpeg lives in installed/<triplet>/lib, which is not
# on the bare-name search path -> macOS CI proved `ld: library 'avformat' not found`
# (Ubuntu is unaffected: apt Qt loads the plugin at runtime). Adding the vcpkg
# installed lib directory to this target's link search path resolves those bare names.
if(DEFINED VCPKG_INSTALLED_DIR)
    target_link_directories(falcon-desktop PRIVATE
        "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/lib"
    )
endif()

# Daemon RPC backend (JSON-RPC client + aria2 snapshot conversion).
# Base types of the snapshot service layer (TaskSnapshot, etc.) are defined here and are a hard dependency.
if(NOT TARGET falcon_daemon_rpc_client)
    message(FATAL_ERROR
        "falcon-desktop requires falcon_daemon_rpc_client (needs nlohmann_json + CURL). "
        "Keep FALCON_BUILD_DAEMON=ON or install the missing dependencies.")
endif()
target_link_libraries(falcon-desktop PRIVATE falcon_daemon_rpc_client falcon_task_files)
# settings_page_ai_mcp.cpp reads daemon.json and needs falcon::daemon::get_default_config_dir(),
# defined in libs/common's falcon_daemon_core (alias Falcon::daemon_core).
target_link_libraries(falcon-desktop PRIVATE Falcon::daemon_core)

if(WIN32)
  target_link_libraries(falcon-desktop PRIVATE dwmapi)
endif()

# Main window object library (for tests): all application sources except main.cpp form a static library
# for real MainWindow-level regression tests (falcon_desktop_feature_flags_tests in tests/,
# cross-process restart case, F-FLAG-001). Resources are compiled into the library (AUTORCC), so tests
# read the same QSS/icons as the app without duplicating source lists in test targets.
# Must precede add_subdirectory(tests): tests link this target at configure time.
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
        "${FALCON_BUILD_INFO_DIR}"
    )
    add_dependencies(falcon_desktop_window_lib falcon_build_info)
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
    # Expose friend test entry points only in test builds; the production app excludes them
    target_compile_definitions(falcon_desktop_window_lib PRIVATE
        FALCON_DESKTOP_TESTING=1)
    target_compile_features(falcon_desktop_window_lib PRIVATE cxx_std_17)
endif()

# Backend-layer tests (pure C++, no Qt; see tests/CMakeLists.txt)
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

# Offscreen UI screenshot sandbox (OFF by default, see dev/ui_sandbox.cpp): without a display,
# QT_QPA_PLATFORM=offscreen renders each page to PNG for design review / visual regression
option(FALCON_BUILD_UI_SANDBOX "Build offscreen UI screenshot sandbox" OFF)
if(FALCON_BUILD_UI_SANDBOX)
  set(SANDBOX_SOURCES ${SOURCES})
  list(REMOVE_ITEM SANDBOX_SOURCES src/main.cpp)
  # resources.qrc in sources is handled by AUTORCC (same styles/icons as the app;
  # qrc no longer references build-generated .qm files, so there is no translations ordering dependency)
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
      ${CMAKE_CURRENT_SOURCE_DIR}/src
      "${FALCON_BUILD_INFO_DIR}")
  add_dependencies(falcon-ui-sandbox falcon_build_info)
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

# Install targets (macOS uses manual packaging and skips install)
if(NOT APPLE)
  install(TARGETS falcon-desktop
      RUNTIME DESTINATION bin
      LIBRARY DESTINATION lib
      ARCHIVE DESTINATION lib
  )

  # Windows: automatically copy dependent DLLs
  if(WIN32)
    include(GNUInstallDirs)

    # Prefer the windeployqt shipped with the selected Qt6 installation; other Qt distributions on PATH
    # (for example vcpkg's Qt6 tools) look for the wrong Qt6Multimedia.dll and fail deployment.
    # A normal variable overrides any cached find_program result, ensuring it always matches Qt6_DIR.
    get_filename_component(_falcon_qt_bin "${Qt6_DIR}/../../../bin" ABSOLUTE)
    if(EXISTS "${_falcon_qt_bin}/windeployqt.exe")
        set(WINDEPLOYQT_EXECUTABLE "${_falcon_qt_bin}/windeployqt.exe")
    elseif(EXISTS "${_falcon_qt_bin}/windeployqt6.exe")
        set(WINDEPLOYQT_EXECUTABLE "${_falcon_qt_bin}/windeployqt6.exe")
    else()
        find_program(WINDEPLOYQT_EXECUTABLE NAMES windeployqt windeployqt6)
    endif()

    # With a hybrid external Qt + vcpkg Qt6Keychain setup, windeployqt resolves lowercase qt6*
    # add-on DLLs against the Qt bin directory (where qt6keychain.dll is absent) and aborts.
    # For that combination, copy the selected Qt runtime DLLs and platform plugins explicitly, matching the test runtime.
    set(_falcon_windeployqt_hybrid FALSE)
    if(_falcon_external_qt AND TARGET Qt6Keychain::Qt6Keychain)
      get_target_property(_falcon_keychain_dll Qt6Keychain::Qt6Keychain IMPORTED_LOCATION_RELEASE)
      if(NOT _falcon_keychain_dll)
        get_target_property(_falcon_keychain_dll Qt6Keychain::Qt6Keychain IMPORTED_LOCATION)
      endif()
      if(_falcon_keychain_dll)
        get_filename_component(_falcon_keychain_name "${_falcon_keychain_dll}" NAME)
        get_filename_component(_falcon_keychain_dir "${_falcon_keychain_dll}" DIRECTORY)
        if(_falcon_keychain_name MATCHES "^qt6" AND NOT _falcon_keychain_dir STREQUAL _falcon_qt_bin)
          set(_falcon_windeployqt_hybrid TRUE)
        endif()
      endif()
    endif()

    if(WINDEPLOYQT_EXECUTABLE AND NOT _falcon_windeployqt_hybrid)
      # Run windeployqt after linking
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
    elseif(_falcon_windeployqt_hybrid)
      set(_falcon_qt_runtime)
      foreach(_module Core Gui Widgets Network Concurrent Svg Multimedia)
        if(TARGET Qt6::${_module})
          list(APPEND _falcon_qt_runtime "$<TARGET_FILE:Qt6::${_module}>")
        endif()
      endforeach()
      add_custom_command(TARGET falcon-desktop POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:falcon-desktop>/platforms"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:falcon-desktop>/imageformats"
        COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:falcon-desktop>/iconengines"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
          ${_falcon_qt_runtime} "$<TARGET_FILE_DIR:falcon-desktop>"
        COMMENT "Copying external Qt runtime DLLs..."
      )
      foreach(_plugin QOffscreenIntegrationPlugin QWindowsIntegrationPlugin)
        if(TARGET Qt6::${_plugin})
          add_custom_command(TARGET falcon-desktop POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "$<TARGET_FILE:Qt6::${_plugin}>"
              "$<TARGET_FILE_DIR:falcon-desktop>/platforms"
            COMMENT "Copying Qt platform plugins..."
          )
        endif()
      endforeach()
      foreach(_plugin QSvgPlugin QSvgIconPlugin)
        if(TARGET Qt6::${_plugin})
          set(_falcon_plugin_dir "$<TARGET_FILE_DIR:falcon-desktop>/imageformats")
          if(_plugin STREQUAL "QSvgIconPlugin")
            set(_falcon_plugin_dir "$<TARGET_FILE_DIR:falcon-desktop>/iconengines")
          endif()
          add_custom_command(TARGET falcon-desktop POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
              "$<TARGET_FILE:Qt6::${_plugin}>" "${_falcon_plugin_dir}"
            COMMENT "Copying Qt SVG plugins..."
          )
        endif()
      endforeach()
    else()
      message(WARNING "windeployqt not found. Qt DLLs will not be copied automatically.")
    endif()

    # Copy vcpkg runtime DLLs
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

      # Install release runtime DLLs without replacing an externally selected Qt.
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

# Linux desktop integration (app icon + launcher entry; hicolor PNGs are rendered from assets/falcon.svg
# and committed at sizes 16..512). AppImage nightly also takes the 256px icon from the same repo path.
if(UNIX AND NOT APPLE)
  include(GNUInstallDirs)
  install(FILES resources/linux/falcon-desktop.desktop
      DESTINATION ${CMAKE_INSTALL_DATADIR}/applications
  )
  install(DIRECTORY resources/linux/hicolor
      DESTINATION ${CMAKE_INSTALL_DATADIR}/icons
  )
endif()
