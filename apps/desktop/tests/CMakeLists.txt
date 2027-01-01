# Falcon Desktop tests
#
# - backend tests: pure C++, no Qt. Cover both IDownloadBackend implementations:
#   - DaemonRpcBackend with a real JsonRpcServer loopback
#   - InProcessBackend base behavior
# - url tests: UrlDetector regression (uses Qt6::Core QString/QRegularExpression;
#   cloud-link detection rules live in drives::CloudLinkDetector; this pins UI-side behavior)
#
# The Qt service layer (DownloadService) is compiled in the CI Qt6 job together with the desktop app.

find_package(GTest QUIET)
if(NOT GTest_FOUND)
    message(WARNING "GTest not found: skipping falcon-desktop backend tests")
    return()
endif()

find_package(Threads REQUIRED)

enable_testing()

add_executable(falcon_desktop_backend_tests
    download_backend_test.cpp
    trash_store_test.cpp
    search_engine_catalog_test.cpp
    resource_site_policy_test.cpp
    completed_file_policy_test.cpp
    settings_navigation_policy_test.cpp
    about_version_policy_test.cpp
    mcp_template_policy_test.cpp
    tray_badge_policy_test.cpp
    download_service_test.cpp
    ../src/services/download_backend.cpp
    ../src/services/download_service.cpp
)

# The test harness uses the real JsonRpcServer: its symbols live in falcon_daemon_rpc
# (which shares sources with the client library; static archives pull only needed members, no duplicate definitions)
# download_service.cpp is a QObject (Q_OBJECT, handled by AUTOMOC): add Qt6::Core
target_link_libraries(falcon_desktop_backend_tests
    PRIVATE
    Falcon::download
        falcon_desktop_common_services
        falcon_daemon_rpc
        falcon_daemon_rpc_client
        Falcon::protocols
        Falcon::drives
        Qt6::Core
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_desktop_backend_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_SOURCE_DIR}/libs/protocols/tests/unit
)

target_compile_features(falcon_desktop_backend_tests PRIVATE cxx_std_17)
if(TARGET falcon_drive_resource_search)
    # TemplateFeedsRealManager loads the real plugin even in a target-only build.
    add_dependencies(falcon_desktop_backend_tests falcon_drive_resource_search)
endif()

include(GoogleTest)

add_executable(falcon_desktop_single_instance_tests
    single_instance_test.cpp
    ../src/utils/single_instance.cpp
)
target_include_directories(falcon_desktop_single_instance_tests PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_link_libraries(falcon_desktop_single_instance_tests PRIVATE
    Qt6::Core
    Qt6::Network
    GTest::gtest
)
target_compile_features(falcon_desktop_single_instance_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_single_instance_tests DISCOVERY_TIMEOUT 30)

# The cloud plugin location in the build tree is injected by the suite (PluginLoader only searches next to the exe / install prefix;
# test binaries under bin/ cannot find build-tree falcon/plugins .so files, and a load failure causes
# plugin-dependent cases to report load_config=false)
gtest_discover_tests(falcon_desktop_backend_tests
    TEST_FILTER "-DownloadBackendTest.DaemonNativeTaskLifecycleKeepsGid-TrayBadgePolicyTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES ENVIRONMENT
               "FALCON_PLUGIN_DIR=${CMAKE_BINARY_DIR}/falcon/plugins"
)

gtest_discover_tests(falcon_desktop_backend_tests
    TEST_FILTER "DownloadBackendTest.DaemonNativeTaskLifecycleKeepsGid"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS DLC-004
               ENVIRONMENT "FALCON_PLUGIN_DIR=${CMAKE_BINARY_DIR}/falcon/plugins"
)

gtest_discover_tests(falcon_desktop_backend_tests
    TEST_FILTER "SettingsNavigationPolicyTest.*:AboutVersionPolicyTest.*:McpTemplatePolicyTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-004
               ENVIRONMENT "FALCON_PLUGIN_DIR=${CMAKE_BINARY_DIR}/falcon/plugins"
)

gtest_discover_tests(falcon_desktop_backend_tests
    TEST_FILTER "TrayBadgePolicyTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-007
               ENVIRONMENT "FALCON_PLUGIN_DIR=${CMAKE_BINARY_DIR}/falcon/plugins"
)


# UI-UX-008 Qt-free upload empty-state policy unit tests
add_executable(falcon_desktop_upload_policy_tests
    upload_empty_policy_test.cpp
)
target_link_libraries(falcon_desktop_upload_policy_tests
    PRIVATE falcon_desktop_common_services GTest::gtest_main Threads::Threads)
target_include_directories(falcon_desktop_upload_policy_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_upload_policy_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_upload_policy_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-008
)

# UI-UX-009 Qt-free no-tray exit confirmation policy unit tests
add_executable(falcon_desktop_linux_tray_exit_tests
    linux_tray_exit_policy_test.cpp
)
target_link_libraries(falcon_desktop_linux_tray_exit_tests
    PRIVATE falcon_desktop_common_services GTest::gtest_main Threads::Threads)
target_include_directories(falcon_desktop_linux_tray_exit_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_linux_tray_exit_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_linux_tray_exit_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-009
)

# UI-UX-009 three-choice dialog (QApplication + offscreen, custom main)
add_executable(falcon_desktop_tray_exit_dialog_tests
    tray_exit_dialog_test.cpp
    ../src/utils/tray_exit_dialog.cpp
)
target_link_libraries(falcon_desktop_tray_exit_dialog_tests
    PRIVATE falcon_desktop_common_services
           Qt6::Core Qt6::Gui Qt6::Widgets GTest::gtest Threads::Threads)
target_include_directories(falcon_desktop_tray_exit_dialog_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_tray_exit_dialog_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_tray_exit_dialog_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-009
)

# UI-UX-010 Qt-free OpenWrt LuCI / fnOS console contract unit tests
add_executable(falcon_desktop_nas_console_tests
    nas_console_policy_test.cpp
)
target_link_libraries(falcon_desktop_nas_console_tests
    PRIVATE falcon_desktop_common_services GTest::gtest_main Threads::Threads)
target_include_directories(falcon_desktop_nas_console_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_nas_console_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_nas_console_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-010
)

# UI-UX-005 Qt-free new-download and file-detail policy unit tests
add_executable(falcon_desktop_download_dialog_tests
    download_dialog_policy_test.cpp
)
target_link_libraries(falcon_desktop_download_dialog_tests
    PRIVATE falcon_desktop_common_services GTest::gtest_main Threads::Threads)
target_include_directories(falcon_desktop_download_dialog_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_download_dialog_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_download_dialog_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-005
)

# UI-UX-005 new-download dialog Qt regression (collapsed advanced change count; custom main)
add_executable(falcon_desktop_add_dialog_tests
    add_download_dialog_test.cpp
    ../src/dialogs/add_download_dialog.cpp
    ../src/utils/url_detector.cpp
)
target_link_libraries(falcon_desktop_add_dialog_tests
    PRIVATE falcon_desktop_common_services
           Falcon::drives
           Qt6::Core Qt6::Gui Qt6::Widgets
           GTest::gtest Threads::Threads)
target_include_directories(falcon_desktop_add_dialog_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_add_dialog_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_add_dialog_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-005
)

# UI-UX-006 Qt-free visual spec policy unit tests
add_executable(falcon_desktop_visual_policy_tests
    visual_spec_policy_test.cpp
)
target_link_libraries(falcon_desktop_visual_policy_tests
    PRIVATE falcon_desktop_common_services GTest::gtest_main Threads::Threads)
target_include_directories(falcon_desktop_visual_policy_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_visual_policy_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_visual_policy_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-006
)

# UI-UX-006 cross-theme/scale offscreen visual spec audit (100/125/150/200%)
add_executable(falcon_desktop_visual_spec_tests
    visual_spec_audit_test.cpp
    ../resources.qrc
)
target_link_libraries(falcon_desktop_visual_spec_tests
    PRIVATE
        Qt6::Core Qt6::Gui Qt6::Widgets Qt6::Network Qt6::Concurrent Qt6::Svg
        GTest::gtest Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_visual_spec_tests PRIVATE dwmapi)
endif()
target_compile_definitions(falcon_desktop_visual_spec_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)
target_include_directories(falcon_desktop_visual_spec_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/.. ${CMAKE_CURRENT_SOURCE_DIR}/../src)
target_compile_features(falcon_desktop_visual_spec_tests PRIVATE cxx_std_17)
foreach(_pair "100:1.00" "125:1.25" "150:1.50" "200:2.00")
    string(REPLACE ":" ";" _parts "${_pair}")
    list(GET _parts 0 _scale)
    list(GET _parts 1 _factor)
    add_test(NAME UI-UX-006.VisualAuditScale${_scale}
        COMMAND falcon_desktop_visual_spec_tests)
    set_tests_properties(UI-UX-006.VisualAuditScale${_scale}
        PROPERTIES LABELS UI-UX-006
                   ENVIRONMENT "QT_SCALE_FACTOR=${_factor};FALCON_AUDIT_SCALE_PERCENT=${_scale}")
endforeach()

# UrlDetector tests: the single source of truth for cloud-link rules is drives::CloudLinkDetector;
# this target pins the migrated UI-side behavior (detection/priority/filename formatting/display-name directory).
# deep_link: falcon:// deep-link parameter decoding (FullyDecoded regression, LINK-007).
add_executable(falcon_desktop_url_tests
    url_detector_test.cpp
    deep_link_test.cpp
    ../src/utils/deep_link.cpp
)

target_link_libraries(falcon_desktop_url_tests
    PRIVATE
        falcon_desktop_ui_utilities
        Qt6::Core
        Falcon::drives
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_desktop_url_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_url_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_url_tests
    DISCOVERY_TIMEOUT 30
)

# Manual task ordering tests (pure C++, no Qt): core semantics of drag-and-drop ordering
# (visible-subset swap / unknown tasks last / serialization tolerance) are pinned here.
add_executable(falcon_desktop_order_tests
    task_order_test.cpp
)

target_link_libraries(falcon_desktop_order_tests
    PRIVATE
        falcon_desktop_common_services
        Falcon::core
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_desktop_order_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_order_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_order_tests
    DISCOVERY_TIMEOUT 30
)

# Two-view task visibility tests (pure C++ header inline functions, no Qt):
# pins that Failed tasks belong to the downloading view (retryable, never silently disappear).
add_executable(falcon_desktop_visibility_tests
    task_visibility_test.cpp
)

target_link_libraries(falcon_desktop_visibility_tests
    PRIVATE
        Falcon::core
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_desktop_visibility_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_visibility_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_visibility_tests
    DISCOVERY_TIMEOUT 30
)

# Update version comparison tests (static pure functions, zero network): check_for_updates() itself
# hits the real GitHub API (network red line); this target pins only the offline-testable surface:
# full is_newer_tag_version semantics + single source of truth for current_version.
add_executable(falcon_desktop_update_tests
    update_checker_test.cpp
    ../src/services/update_checker.cpp
)

target_link_libraries(falcon_desktop_update_tests
    PRIVATE
        Qt6::Core
        Qt6::Network
        Falcon::core
        GTest::gtest
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_desktop_update_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        "${CMAKE_CURRENT_BINARY_DIR}/../generated"
)
add_dependencies(falcon_desktop_update_tests falcon_build_info)

target_compile_features(falcon_desktop_update_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_update_tests
    DISCOVERY_TIMEOUT 30
)

# IPC server loopback tests (real QTcpServer/QTcpSocket chain): 09-19 automation batch
# offscreen + curl smoke, pinning the '/v1/add responds before dispatch' fix as a regression case.
# Custom main (driven by QCoreApplication event loop, no gtest_main).
add_executable(falcon_desktop_ipc_tests
    ipc_server_test.cpp
    ../src/ipc/http_server.cpp
)

target_link_libraries(falcon_desktop_ipc_tests
    PRIVATE
        Qt6::Core
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_ipc_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_ipc_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_ipc_tests
    DISCOVERY_TIMEOUT 30
)

# ClipboardMonitor tests (first QApplication-level test base): QClipboard requires a platform
# plugin, so verification uses xvfb-run (xcb); without a display, main falls back to offscreen
# (in-process clipboard round-trip and the changed signal both work on offscreen, verified by probe).
# Custom main (QApplication + platform selection, no gtest_main).
add_executable(falcon_desktop_clipboard_tests
    clipboard_monitor_test.cpp
    ../src/utils/clipboard_monitor.cpp
)

target_link_libraries(falcon_desktop_clipboard_tests
    PRIVATE
        falcon_desktop_ui_utilities
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Falcon::drives
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_clipboard_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_clipboard_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_clipboard_tests
    DISCOVERY_TIMEOUT 30
)

# StorageService tests (QCoreApplication level): success paths use the loopback
# MockHttpServer (shared storage test base); failure paths use 127.0.0.1:1 connection refused
# Dialog -> download engine option mapping regression (UI-DL-001 / UI-RD-002 diff 44 wiring):
# save path / filename / UA flow from AddDownloadDialog into DownloadOptions; loopback
# MockHttpServer serves the request and asserts the UA header + written file. Single-column engine, no external network.
add_executable(falcon_desktop_add_task_tests
    add_download_task_from_dialog_test.cpp
    download_request_service_test.cpp
    ../src/services/download_request_options.cpp
    ../src/dialogs/add_download_dialog.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_add_task_tests
    PRIVATE
        falcon_desktop_ui_utilities
        falcon_desktop_common_services
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Falcon::core
        Falcon::protocols
        Falcon::drives
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_add_task_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_SOURCE_DIR}/libs/protocols/plugins/http
        ${CMAKE_SOURCE_DIR}/libs/storage/tests/unit
        ${CMAKE_SOURCE_DIR}/libs/drives/include
)

target_compile_features(falcon_desktop_add_task_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_add_task_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES QT_QPA_PLATFORM offscreen
)

# Failure path uses 127.0.0.1:1 connection refused -- no external network. Custom main (QSettings
# isolated in a temp directory + QCoreApplication).
add_executable(falcon_desktop_storage_tests
    storage_service_test.cpp
    ../src/services/storage_service.cpp
)

target_link_libraries(falcon_desktop_storage_tests
    PRIVATE
        Qt6::Core
        Qt6::Concurrent
        Falcon::storage
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_storage_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/storage/tests/unit
)

target_compile_features(falcon_desktop_storage_tests PRIVATE cxx_std_17)
target_compile_definitions(falcon_desktop_storage_tests PRIVATE
    $<$<BOOL:${FALCON_ENABLE_STORAGE_SFTP}>:FALCON_ENABLE_STORAGE_SFTP>
    $<$<BOOL:${FALCON_ENABLE_STORAGE_SMB}>:FALCON_ENABLE_STORAGE_SMB>)

gtest_discover_tests(falcon_desktop_storage_tests
    DISCOVERY_TIMEOUT 30
)

# ThemeManager family-switch regression tests (QApplication level): pin the set_family() contract
# -- QSS/QPalette/icon checkbox family variants/floating speed widget change consistently +
# stylesheet cache invalidation + family_changed signal semantics (orthogonal to theme_changed).
# resources.qrc in sources is compiled by AUTORCC (stylesheet() loads via qrc,
# same styles as the app). Custom main (QApplication + offscreen fallback,
# no gtest_main).
add_executable(falcon_desktop_theme_tests
    theme_manager_test.cpp
    ../src/utils/theme_manager.cpp
    ../src/widgets/speed_float_widget.cpp
    ../src/widgets/status_bar.cpp
    ../src/widgets/tray_menu.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_theme_tests
    PRIVATE
        falcon_desktop_ui_utilities
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Svg
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_theme_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        # status_style.hpp directly includes <falcon/event_listener.hpp> (the main desktop target
        # gets it transitively via falcon_daemon_rpc_client; this test target does not link that, so add it explicitly)
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/include
)

target_compile_features(falcon_desktop_theme_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_theme_tests
    DISCOVERY_TIMEOUT 30
)

# DownloadPage multi-select batch action regression tests (QApplication level, todo UI-DL-007):
# pin completed-view multi-select contract -- view switches update selection mode, snapshot refresh preserves selection by task id,

# batch delete emits only selected items, select-all covers all visible rows. Custom main
# (QApplication + offscreen fallback, no gtest_main).
add_executable(falcon_desktop_page_tests
    download_page_test.cpp
    download_queue_policy_test.cpp
    download_stats_page_test.cpp
    file_preview_test.cpp
    tray_status_test.cpp
    autostart_test.cpp
    ../src/pages/download_page.cpp
    ../src/pages/download_page_selection.cpp
    ../src/pages/download_page_actions.cpp
    ../src/pages/download_page_grid.cpp
    ../src/services/download_queue_policy.cpp
    ../src/pages/download_stats_page.cpp
    ../src/dialogs/add_download_dialog.cpp
    ../src/dialogs/link_favorites_dialog.cpp
    ../src/dialogs/device_picker_dialog.cpp
    ../src/dialogs/connection_detail_dialog.cpp
    ../src/dialogs/file_preview.cpp
    ../src/widgets/task_table_widget.cpp
    ../src/widgets/tray_status.cpp
    ../src/widgets/tray_menu.cpp
    ../src/services/autostart.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_page_tests
    PRIVATE
        falcon_desktop_ui_utilities
        falcon_desktop_archive_services
        falcon_desktop_common_services
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Svg
        Qt6::Multimedia
        Qt6::Concurrent
        falcon_daemon_rpc_client
        Falcon::core
        Falcon::drives
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_page_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_page_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_page_tests
    TEST_FILTER "-TrayBadgeTest.*:TrayIconTest.*:TrayStatusSummaryTest.*:TrayMenuPreviewTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES ENVIRONMENT
               "FALCON_PLUGIN_DIR=${CMAKE_BINARY_DIR}/falcon/plugins"
)

gtest_discover_tests(falcon_desktop_page_tests
    TEST_FILTER "TrayBadgeTest.*:TrayIconTest.*:TrayStatusSummaryTest.*:TrayMenuPreviewTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-007
               ENVIRONMENT "FALCON_PLUGIN_DIR=${CMAKE_BINARY_DIR}/falcon/plugins"
)

# Discovery page search-area widget regression (UI-RD-002 diffs 9/10/11): search row and size
# filter row share one static card; sort/unit use #viewSegmented, with data still carried by
# a hidden QComboBox kept in two-way sync. Custom main (QApplication + offscreen,
# XDG_CONFIG_HOME pointed at a temp dir to isolate engines.json writes).
add_executable(falcon_desktop_discovery_tests
    discovery_page_test.cpp
    ../src/pages/discovery_page.cpp
    ../src/services/search_service.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_discovery_tests
    PRIVATE
        falcon_desktop_common_services
        falcon_desktop_ui_utilities
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Svg
        Qt6::Concurrent
        falcon_daemon_rpc_client
        Falcon::core
        Falcon::drives
        Falcon::protocols
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_discovery_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_discovery_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_discovery_tests
    DISCOVERY_TIMEOUT 30
)

# Trash page widget regression (UI-RD-002 006-recycle screen comparison): first column header
# '标题', filename DemiBold, header clear button in .btn.sm.danger style (#trashClearButton),
# header description derived from retention-days setting, inline button entryId contract. Custom main
# (QApplication + offscreen, XDG_CONFIG_HOME pointed at a temp dir to isolate QSettings writes).
add_executable(falcon_desktop_trash_page_tests
    trash_page_test.cpp
    ../src/pages/trash_page.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_trash_page_tests
    PRIVATE
        falcon_desktop_ui_utilities
        Qt6::Core
        Qt6::Gui
        Qt6::Svg
        Qt6::Widgets
        falcon_task_files
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_trash_page_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_trash_page_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_trash_page_tests
    DISCOVERY_TIMEOUT 30
)

# StatusBar semantic status badge regression tests (UI-ELEVATION-001 round 3): hidden at zero,
# shown with dot/count when non-zero, four chipStatus keys map 1:1 to QSS attribute selectors.
# Custom main (QApplication + offscreen fallback).
add_executable(falcon_desktop_status_bar_tests
    status_bar_test.cpp
    ../src/widgets/status_bar.cpp
)

target_include_directories(falcon_desktop_status_bar_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/include
)

target_link_libraries(falcon_desktop_status_bar_tests
    PRIVATE
        falcon_desktop_ui_utilities
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_status_bar_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_status_bar_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_status_bar_tests
    DISCOVERY_TIMEOUT 30
)

# Feature-flag sidebar visibility regression tests (todo F-FLAG-001):
# "a feature group turned off in Settings disappears from the sidebar".
# Links the real SideBar and SettingsPage, and the real MainWindow for the
# relaunch regression (falcon_desktop_window_lib, defined in
# apps/desktop/CMakeLists.txt — the whole app minus main.cpp). Custom main
# (QApplication + offscreen fallback, isolated XDG_CONFIG_HOME).
add_executable(falcon_desktop_feature_flags_tests
    feature_flags_test.cpp
)

target_link_libraries(falcon_desktop_feature_flags_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_feature_flags_tests PRIVATE dwmapi)
endif()

# The friend test entry in MainWindow is gated by this macro (absent in production); test TUs must be compiled
# with the same macro as the object library, otherwise friend access is invisible
target_compile_definitions(falcon_desktop_feature_flags_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_feature_flags_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_feature_flags_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_feature_flags_tests
    TEST_FILTER "-MainWindowNoTrayExitTest.*"
    DISCOVERY_TIMEOUT 30
)

gtest_discover_tests(falcon_desktop_feature_flags_tests
    TEST_FILTER "MainWindowNoTrayExitTest.*"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-009
)

# DIAG-004 privacy and diagnostics settings regression: local policy persistence, report governance, and settings widgets.
# Reuses the whole desktop window library; QSettings/QStandardPaths isolated to a temp directory.
add_executable(falcon_desktop_diagnostics_tests
    diagnostics_settings_test.cpp
)

target_link_libraries(falcon_desktop_diagnostics_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_diagnostics_tests PRIVATE dwmapi)
endif()

target_compile_definitions(falcon_desktop_diagnostics_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_diagnostics_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_diagnostics_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_diagnostics_tests
    DISCOVERY_TIMEOUT 30
)

# AI and MCP settings section regression: widgets in place, daemon.json read/write patch (preserving other keys),
# MCP URL derivation, client config preview, secret/password echo, and daemon-disabled status text.
# APPDATA/HOME isolated to a temp directory; never touches real user config.
add_executable(falcon_desktop_ai_mcp_settings_tests
    settings_page_ai_mcp_test.cpp
)

target_link_libraries(falcon_desktop_ai_mcp_settings_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_ai_mcp_settings_tests PRIVATE dwmapi)
endif()

target_compile_definitions(falcon_desktop_ai_mcp_settings_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_ai_mcp_settings_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_ai_mcp_settings_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_ai_mcp_settings_tests
    DISCOVERY_TIMEOUT 30
)

# UI-UX-002 resource site and search regression: four-state settings summary, auto-save on toggle,
# write-failure rollback and retry, read-failure preserves original file, candidate template confirmation, and discovery return sync.
add_executable(falcon_desktop_resource_site_tests
    resource_site_settings_test.cpp
)

target_link_libraries(falcon_desktop_resource_site_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_resource_site_tests PRIVATE dwmapi)
endif()

target_compile_definitions(falcon_desktop_resource_site_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_resource_site_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_resource_site_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_resource_site_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-002
)

# UI-UX-003 completed-file discovery regression: multi-suffix classification, same-name different-directory disambiguation,
# completion-time ordering/seeding retention, copy-path, and two-button empty-state contract.
add_executable(falcon_desktop_completed_file_tests
    completed_file_page_test.cpp
    batch_download_dialog_test.cpp
    media_index_test.cpp
    media_lookup_test.cpp
    resource_source_and_connection_test.cpp
)

target_link_libraries(falcon_desktop_completed_file_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_completed_file_tests PRIVATE dwmapi)
endif()

target_compile_definitions(falcon_desktop_completed_file_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_completed_file_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_completed_file_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_completed_file_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-003
)

# UI-UX-004 settings navigation / software update & about split / network & MCP regression
add_executable(falcon_desktop_settings_navigation_tests
    settings_navigation_page_test.cpp
)

target_link_libraries(falcon_desktop_settings_navigation_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_settings_navigation_tests PRIVATE dwmapi)
endif()

target_compile_definitions(falcon_desktop_settings_navigation_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_settings_navigation_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_settings_navigation_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_settings_navigation_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-004
)

# UI-UX-008 upload task and upload history empty-state regression
# resources.qrc is compiled by AUTORCC so ThemeManager can load the real QSS in
# the empty-state visual-weight regression.
add_executable(falcon_desktop_upload_empty_tests
    upload_empty_page_test.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_upload_empty_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        GTest::gtest
        Threads::Threads
        falcon_desktop_window_lib
        OpenSSL::Crypto
        Qt6Keychain::Qt6Keychain
)
if(WIN32)
    target_link_libraries(falcon_desktop_upload_empty_tests PRIVATE dwmapi)
endif()

target_compile_definitions(falcon_desktop_upload_empty_tests PRIVATE
    FALCON_DESKTOP_TESTING=1)

target_include_directories(falcon_desktop_upload_empty_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_upload_empty_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_upload_empty_tests
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-008
)

# 'Send to another device' target-device selection regression (QApplication level, todo UI-D2D-001):
# pins the design direction -- online selectable, offline disabled with reason, empty-state disabled text,
# still-online devices stay selected after full replacement. Custom main (QApplication + offscreen fallback).
add_executable(falcon_desktop_device_picker_tests
    device_picker_dialog_test.cpp
    ../src/dialogs/device_picker_dialog.cpp
)

target_link_libraries(falcon_desktop_device_picker_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_device_picker_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_device_picker_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_device_picker_tests
    DISCOVERY_TIMEOUT 30
)

# Signed plugin marketplace permission dialog and install seam regression (PLUGIN-MARKET-001 permission UI):
# dialog rendering / grant persistence / cancel-without-grant + Qt-free install service (local signed index built with
# MarketIndexBuilder, gate seam drives allow/deny). Custom main
# (QApplication + offscreen fallback).
find_package(OpenSSL REQUIRED)
add_executable(falcon_desktop_market_tests
    plugin_permission_dialog_test.cpp
    market_install_service_test.cpp
    ../src/dialogs/plugin_permission_dialog.cpp
    ../src/services/market_install_service.cpp
)

target_link_libraries(falcon_desktop_market_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Falcon::drives
        OpenSSL::Crypto
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_market_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_market_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_market_tests
    DISCOVERY_TIMEOUT 30
)

# NAS task panel and device signed-claim regression (todo NAS-014): claim wire protocol
# (Ed25519/sha256/single-use nonce, verified locally against daemon strong-identity gate semantics) +
# task panel behavior (INasTaskClient fake: list / pause with gid / rejection text / empty state).
# Custom main (QApplication + offscreen fallback).
find_package(OpenSSL REQUIRED)
add_executable(falcon_desktop_nas_tests
    nas_claim_signer_test.cpp
    nas_tasks_dialog_test.cpp
    ../src/services/nas_claim_signer.cpp
    ../src/services/nas_task_client.cpp
    ../src/dialogs/nas_tasks_dialog.cpp
)

target_link_libraries(falcon_desktop_nas_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Concurrent
        falcon_daemon_rpc_client
        OpenSSL::Crypto
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_nas_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_nas_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_nas_tests
    DISCOVERY_TIMEOUT 30
)

# Friend row -> paired receiver match regression (todo UI-SOC-002): id wins,
# name is a fallback, unmatched never guesses a target. Qt Core only
# (QString), so plain gtest_main suffices.
add_executable(falcon_desktop_friend_transfer_tests
    friend_transfer_test.cpp
    ../src/services/friend_transfer.cpp
)

target_link_libraries(falcon_desktop_friend_transfer_tests
    PRIVATE
        Qt6::Core
        GTest::gtest_main
)

target_include_directories(falcon_desktop_friend_transfer_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_friend_transfer_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_friend_transfer_tests
    DISCOVERY_TIMEOUT 30
)

# Extraction engine tests (archive_extract): independent of the page layer; when libarchive is absent,
# engine code still compiles and cases self-skip via available()
add_executable(falcon_desktop_archive_tests
    archive_extract_test.cpp
)

target_link_libraries(falcon_desktop_archive_tests
    PRIVATE
        falcon_desktop_archive_services
        Qt6::Core
        GTest::gtest_main
        Threads::Threads
)
if(LibArchive_FOUND)
    target_compile_definitions(falcon_desktop_archive_tests PRIVATE
        FALCON_DESKTOP_HAVE_LIBARCHIVE)
endif()

target_include_directories(falcon_desktop_archive_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

# UI-SEND-003: chunked device-to-device transfer engine (docs/design/device-transfer.md)
add_executable(falcon_desktop_transfer_tests
    file_transfer_test.cpp
)

target_link_libraries(falcon_desktop_transfer_tests
    PRIVATE
        falcon_desktop_sync_services
        Qt6::Core
        Qt6::Network
        GTest::gtest_main
        Threads::Threads
)

target_include_directories(falcon_desktop_transfer_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

gtest_discover_tests(falcon_desktop_transfer_tests
    DISCOVERY_TIMEOUT 30
)

# ClipboardSyncService tests (UI-SYNC-001, docs/design/device-transfer.md 4e):
# per-end in-memory clipboard + in-memory duplex pipe, toggle via real LocalStore (XDG_CONFIG_HOME
# isolated in a temp dir) -- text over the wire / immediate stop on toggle (both directions) / loop suppression / size gate
add_executable(falcon_desktop_clipboard_sync_tests
    clipboard_sync_test.cpp
)

target_link_libraries(falcon_desktop_clipboard_sync_tests
    PRIVATE
        falcon_desktop_sync_services
        Qt6::Core
        Qt6::Gui
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_clipboard_sync_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_clipboard_sync_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_clipboard_sync_tests
    DISCOVERY_TIMEOUT 30
)

# DownloadHistorySyncService tests (UI-SYNC-002, docs/design/device-transfer.md 4f):
# frame round-trip / merge dedup (key (task_id, device)) / newer wins / source device on separate line / bidirectional toggle gate
add_executable(falcon_desktop_task_sync_tests
    task_history_sync_test.cpp
)

target_link_libraries(falcon_desktop_task_sync_tests
    PRIVATE
        falcon_desktop_sync_services
        Qt6::Core
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_task_sync_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_task_sync_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_task_sync_tests
    DISCOVERY_TIMEOUT 30
)

# DictionarySyncService tests (UI-SYNC-003, docs/design/device-transfer.md 4g):
# real dictionary add/delete (tombstone rows retained) / frame round-trip with tombstones / entry-level clock merge / bidirectional toggle gate /
# two-end convergence (one mutual push yields identical terms, deleted words do not resurrect)
add_executable(falcon_desktop_dict_sync_tests
    dictionary_sync_test.cpp
)

target_link_libraries(falcon_desktop_dict_sync_tests
    PRIVATE
        falcon_desktop_sync_services
        Qt6::Core
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_dict_sync_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_dict_sync_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_dict_sync_tests
    DISCOVERY_TIMEOUT 30
)

# PhraseSyncService tests (UI-SYNC-004, docs/design/device-transfer.md 4h):
# add/update/delete lifecycle (stable id across updates) / frame round-trip / clock merge of three ops / propagation gate
# disabling keeps local data / two-end convergence
add_executable(falcon_desktop_phrase_sync_tests
    phrase_sync_test.cpp
)

target_link_libraries(falcon_desktop_phrase_sync_tests
    PRIVATE
        falcon_desktop_sync_services
        Qt6::Core
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_phrase_sync_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_phrase_sync_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_phrase_sync_tests
    DISCOVERY_TIMEOUT 30
)

# LAN-005: LAN resource visibility policy and local publish/revoke persistence.
# Reuses real LocalStore (XDG_CONFIG_HOME isolated to a temp dir); no remote task control.
add_executable(falcon_desktop_lan_resource_tests
    lan_resource_policy_test.cpp
)
target_link_libraries(falcon_desktop_lan_resource_tests
    PRIVATE
        falcon_desktop_sync_services
        Qt6::Core
        GTest::gtest
        Threads::Threads
)
target_include_directories(falcon_desktop_lan_resource_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_compile_features(falcon_desktop_lan_resource_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_lan_resource_tests DISCOVERY_TIMEOUT 30)

target_compile_features(falcon_desktop_archive_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_archive_tests
    DISCOVERY_TIMEOUT 30
)

# ExtractionService semantic tests (todo F-DL-EXTRACT): allowlist / default destination /
# auto-extract override precedence + per-archive busy guard against concurrency (real zip created on the fly; job completion
# waited on by spinning the event loop). Custom main (QCoreApplication, no gtest_main);
# when libarchive is absent, pure semantic cases still run and job cases self-skip via available()
add_executable(falcon_desktop_extraction_tests
    extraction_service_test.cpp
)

target_link_libraries(falcon_desktop_extraction_tests
    PRIVATE
        falcon_desktop_archive_services
        Qt6::Core
        Qt6::Concurrent
        GTest::gtest
        Threads::Threads
)
if(LibArchive_FOUND)
    target_compile_definitions(falcon_desktop_extraction_tests PRIVATE
        FALCON_DESKTOP_HAVE_LIBARCHIVE)
endif()

target_include_directories(falcon_desktop_extraction_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_extraction_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_extraction_tests
    DISCOVERY_TIMEOUT 30
)

# CloudPage external carry-upload regression (QApplication level, todo UI-CLOUD-004):
# 'Add to cloud' chain -- pending -> auto-dispatch on connect -> completion refreshes directory with remote results;
# storages without upload support (OSS) stay pending with zero PUTs. Injected StorageService + loopback
# MockHttpServer (shared storage test base), no external network. Custom main (QApplication
# + offscreen fallback, app name isolated from production).
add_executable(falcon_desktop_cloud_page_tests
    cloud_page_test.cpp
    ../src/pages/cloud_page.cpp
    ../src/pages/cloud_page_aux.cpp
    ../src/dialogs/plugin_permission_dialog.cpp
    ../src/services/market_install_service.cpp
    ../src/services/storage_service.cpp
    ../src/utils/theme_manager.cpp
    ../src/utils/theme_tokens.hpp
    ../src/utils/theme_manager.hpp
    ../src/utils/status_style.hpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_cloud_page_tests
    PRIVATE
        Falcon::drives
        falcon_daemon_rpc_client
        falcon_desktop_ui_utilities
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        Falcon::storage
        Falcon::core
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_cloud_page_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/storage/tests/unit
)

target_compile_features(falcon_desktop_cloud_page_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_cloud_page_tests
    DISCOVERY_TIMEOUT 30
)

# NasNodesPage node card 'Open directory' regression (todo NAS-008):
# node card -> browse_node_requested signal + CloudStorageConfig mapping pinned;
# LocalStore writes follow XDG_CONFIG_HOME into a temp dir, isolated from real config.
# Custom main (QApplication + offscreen fallback, app name isolated from production).
add_executable(falcon_desktop_device_tests
    device_pages_test.cpp
    ../src/pages/device_pages.cpp
    ../src/pages/social_pages.cpp
    ../src/pages/share_records_page.cpp
    ../src/dialogs/connection_detail_dialog.cpp
    ../src/dialogs/flow_dialogs.cpp
    ../src/dialogs/task_detail_dialog.cpp
    ../src/dialogs/file_preview.cpp
    ../src/utils/qr_code.cpp
    ../src/utils/quirc/quirc.c
    ../src/utils/quirc/identify.c
    ../src/utils/quirc/decode.c
    ../src/utils/quirc/version_db.c
    ../src/widgets/tray_menu.cpp
    ../src/widgets/proto_page.cpp
    ../src/services/storage_service.cpp
    ../src/services/account_client.cpp
    ../src/services/group_key_crypto.cpp
    ../src/services/secure_secret_store.cpp
    ../src/services/group_key_service.cpp
    ../resources.qrc
)

target_link_libraries(falcon_desktop_device_tests
    PRIVATE
        falcon_desktop_common_services
        falcon_desktop_ui_utilities
        falcon_desktop_archive_services
        falcon_desktop_sync_services
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        Qt6::Concurrent
        Qt6::Svg
        Qt6::Multimedia
        Qt6Keychain::Qt6Keychain
        OpenSSL::Crypto
        Falcon::storage
        Falcon::core
        falcon_daemon_rpc_client
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_device_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_device_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_device_tests
    TEST_FILTER "-NasWebPageTest.ConsoleKindAndBoundaryMatchesRealRpc"
    DISCOVERY_TIMEOUT 30
)
gtest_discover_tests(falcon_desktop_device_tests
    TEST_FILTER "NasWebPageTest.ConsoleKindAndBoundaryMatchesRealRpc"
    DISCOVERY_TIMEOUT 30
    PROPERTIES LABELS UI-UX-010)

# AccountClient loopback tests (ACC-SRV-004): QCoreApplication event loop + real
# QTcpServer fake accountd + real QNetworkAccessManager, covering register/session/profile/
# device/change-email REST contracts and local credential persistence. Custom main (no gtest_main).
add_executable(falcon_desktop_account_tests
    account_client_test.cpp
    ../src/services/account_client.cpp
)

target_link_libraries(falcon_desktop_account_tests
    PRIVATE
        Qt6::Core
        Qt6::Network
        GTest::gtest
        Threads::Threads
)

target_include_directories(falcon_desktop_account_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
)

target_compile_features(falcon_desktop_account_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_account_tests
    DISCOVERY_TIMEOUT 30
)

# Group-key wrapping uses the same X25519/HKDF-SHA256/AES-256-GCM family as
# the swarm relay, with explicit group/version/device binding in its envelope.
add_executable(falcon_desktop_group_key_crypto_tests
    group_key_crypto_test.cpp
    ../src/services/group_key_crypto.cpp
)
target_link_libraries(falcon_desktop_group_key_crypto_tests
    PRIVATE OpenSSL::Crypto GTest::gtest GTest::gtest_main
)
target_include_directories(falcon_desktop_group_key_crypto_tests
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src
)
target_compile_features(falcon_desktop_group_key_crypto_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_group_key_crypto_tests DISCOVERY_TIMEOUT 30)

# Exercise the real Windows Credential Manager backend with a unique,
# self-cleaning entry. Other platforms use their desktop secret service and
# are validated by packaging/build CI rather than a headless vault test.
if(WIN32)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_executable(falcon_desktop_secret_store_tests
        secure_secret_store_test.cpp
        ../src/services/secure_secret_store.cpp
    )
    target_link_libraries(falcon_desktop_secret_store_tests
        PRIVATE Qt6::Core Qt6::Test Qt6Keychain::Qt6Keychain GTest::gtest)
    target_include_directories(falcon_desktop_secret_store_tests
        PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/../src)
    target_compile_features(falcon_desktop_secret_store_tests PRIVATE cxx_std_17)
    gtest_discover_tests(falcon_desktop_secret_store_tests DISCOVERY_TIMEOUT 30)
endif()

# DLC-104k: test-only legacy session harness lives outside installed headers
# PLUGCAT-002 remote catalog trust root and signed catalog browsing tests
add_executable(falcon_desktop_remote_catalog_tests
    remote_catalog_browser_test.cpp
)
target_link_libraries(falcon_desktop_remote_catalog_tests
    PRIVATE
        Qt6::Core
        Qt6::Gui
        Qt6::Widgets
        Qt6::Network
        nlohmann_json::nlohmann_json
        Falcon::drives
        OpenSSL::Crypto
        GTest::gtest
        Threads::Threads
)
target_include_directories(falcon_desktop_remote_catalog_tests
    PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/..
        ${CMAKE_CURRENT_SOURCE_DIR}/../src
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/include
)
target_compile_features(falcon_desktop_remote_catalog_tests PRIVATE cxx_std_17)
gtest_discover_tests(falcon_desktop_remote_catalog_tests
    PROPERTIES LABELS PLUGCAT-002
    DISCOVERY_TIMEOUT 30
)

get_property(_test_include_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
get_target_property(_qt_core_type Qt6::Core TYPE)
if(WIN32 AND _qt_core_type STREQUAL "SHARED_LIBRARY")
    # Discovery runs the executable during the build. Stage one shared runtime
    # before linking any test, even when falcon-desktop itself isn't built.
    set(_test_bin "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    if(CMAKE_CONFIGURATION_TYPES)
        string(APPEND _test_bin "/$<CONFIG>")
    endif()
    set(_test_runtime)
    foreach(_module Core Gui Widgets Network Concurrent Svg Multimedia Test)
        list(APPEND _test_runtime "$<TARGET_FILE:Qt6::${_module}>")
    endforeach()
    if(TARGET Qt6Keychain::Qt6Keychain)
        list(APPEND _test_runtime "$<TARGET_FILE:Qt6Keychain::Qt6Keychain>")
    endif()
    add_custom_target(falcon_desktop_test_runtime
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_test_bin}/platforms"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_test_bin}/imageformats"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${_test_bin}/iconengines"
        COMMAND ${CMAKE_COMMAND} -E copy_if_different ${_test_runtime} "${_test_bin}"
        VERBATIM)
    foreach(_plugin QOffscreenIntegrationPlugin QWindowsIntegrationPlugin)
        if(TARGET Qt6::${_plugin})
            add_custom_command(TARGET falcon_desktop_test_runtime POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt6::${_plugin}>" "${_test_bin}/platforms"
                VERBATIM)
        endif()
    endforeach()
    foreach(_plugin QSvgPlugin QSvgIconPlugin)
        if(TARGET Qt6::${_plugin})
            set(_plugin_dir "${_test_bin}/imageformats")
            if(_plugin STREQUAL "QSvgIconPlugin")
                set(_plugin_dir "${_test_bin}/iconengines")
            endif()
            add_custom_command(TARGET falcon_desktop_test_runtime POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different
                    "$<TARGET_FILE:Qt6::${_plugin}>" "${_plugin_dir}"
                VERBATIM)
        endif()
    endforeach()
    if(DEFINED VCPKG_INSTALLED_DIR AND NOT VCPKG_APPLOCAL_DEPS)
        add_custom_command(TARGET falcon_desktop_test_runtime POST_BUILD
            COMMAND ${CMAKE_COMMAND}
                "-DVCPKG_RUNTIME_BIN=${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/$<$<CONFIG:Debug>:debug/>bin"
                "-DDESTINATION=${_test_bin}"
                "-DFALCON_EXTERNAL_QT=${_falcon_external_qt}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/../cmake/copy_vcpkg_runtime.cmake"
            VERBATIM)
    endif()
endif()
foreach(_tt IN LISTS _test_include_targets)
    if(TARGET falcon_desktop_test_runtime)
        add_dependencies(${_tt} falcon_desktop_test_runtime)
    endif()
    target_include_directories(${_tt} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/tests/support")
endforeach()

add_test(NAME DLC106f.DownloadBackendContractSuite
    COMMAND falcon_desktop_backend_tests --gtest_filter=DownloadBackendTest.*)
set_tests_properties(DLC106f.DownloadBackendContractSuite PROPERTIES LABELS DLC-106f RUN_SERIAL TRUE)
