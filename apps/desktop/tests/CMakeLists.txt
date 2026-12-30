# Falcon Desktop 测试
#
# - backend tests：纯 C++，不依赖 Qt。覆盖 IDownloadBackend 两个实现：
#   - DaemonRpcBackend × 真实 JsonRpcServer 回环
#   - InProcessBackend 基础行为
# - url tests：UrlDetector 回归（依赖 Qt6::Core 的 QString/QRegularExpression；
#   网盘识别规则已迁移到 drives 层 CloudLinkDetector，这里钉住 UI 侧行为）
#
# Qt 服务层（DownloadService）随桌面应用在 CI 的 Qt6 job 中编译验证。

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

# 测试 harness 直接使用真实 JsonRpcServer：其符号在 falcon_daemon_rpc 中
# （含客户端库同源文件，静态库按需拉入成员，无重复定义冲突）
# download_service.cpp 是 QObject（Q_OBJECT，AUTOMOC 处理）：补 Qt6::Core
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

# 网盘插件在构建树的位置随套件注入（PluginLoader 只搜 exe 旁/安装前缀；
# 测试二进制在 bin/ 下找不到构建树 falcon/plugins 的 .so，加载失败会让
# 依赖插件加载的用例报 load_config=false）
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


# UI-UX-008 Qt-free 上传空态策略单测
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

# UI-UX-009 Qt-free 无托盘退出确认策略单测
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

# UI-UX-009 三选一对话框（QApplication + offscreen，自定义 main）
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

# UI-UX-010 Qt-free OpenWrt LuCI / fnOS 控制台契约单测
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

# UI-UX-005 Qt-free 新建下载与文件详情策略单测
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

# UI-UX-005 新建下载弹层 Qt 回归（高级选项收起改动计数；自定义 main）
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

# UI-UX-006 Qt-free 视觉规范策略单测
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

# UI-UX-006 跨主题/缩放离屏视觉规范审计（100/125/150/200% 四档）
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

# UrlDetector 测试：网盘识别规则唯一事实源在 drives 层 CloudLinkDetector，
# 本 target 钉住迁移后的 UI 侧行为（识别/优先级/文件名格式/展示名目录）。
# deep_link：falcon:// 深链参数解码（FullyDecoded 回归，LINK-007）。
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

# 任务手动排序算法测试（纯 C++，无 Qt 依赖）：拖拽排序的核心语义
# （可见子集换位/未知任务排尾/序列化容错）全部在这层钉住。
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

# 任务两视图可见性判定测试（纯 C++ 头文件内联函数，无 Qt 依赖）：
# Failed 归入下载中视图的语义（失败任务可重试，不得凭空消失）在这层钉住。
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

# 检查更新版本比较测试（静态纯函数，零网络）：check_for_updates() 本体
# 访问真实 GitHub API（外网红线），本 target 只钉可离线测试面
# is_newer_tag_version 全语义 + current_version 单一事实源。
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
)

target_compile_features(falcon_desktop_update_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_update_tests
    DISCOVERY_TIMEOUT 30
)

# IPC 服务器回环测试（真实 QTcpServer/QTcpSocket 全链）：自动化 09-19 批次
# 的离屏 + curl 手工冒烟，并把「/v1/add 先应答再派发」修复钉成回归用例。
# 自定义 main（QCoreApplication 事件循环驱动，无 gtest_main）。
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

# ClipboardMonitor 测试（QApplication 级测试基建首发）：QClipboard 需要平台层
# 支撑，验证以 xvfb-run（xcb）为准；无显示环境 main 内自动回落 offscreen
# （进程内剪贴板往返 + changed 信号在 offscreen 均可用——探针实证）。
# 自定义 main（QApplication + 平台选择，无 gtest_main）。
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

# StorageService 测试（QCoreApplication 级）：网络成功路径全走回环
# MockHttpServer（storage 包共享基建），失败路径 127.0.0.1:1 回环连接拒绝
# 对话框 → 下载引擎选项映射回归（UI-DL-001 / UI-RD-002 差异 44 接线面）：
# 保存路径/文件名/UA 从 AddDownloadDialog 落到 DownloadOptions，回环
# MockHttpServer 承接请求并断言 UA 头 + 落盘文件。单栏引擎，不出网。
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

# 失败路径 127.0.0.1:1 回环连接拒绝——不出网。自定义 main（QSettings
# 隔离到临时目录 + QCoreApplication）。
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

gtest_discover_tests(falcon_desktop_storage_tests
    DISCOVERY_TIMEOUT 30
)

# ThemeManager 家族切换回归测试（QApplication 级）：钉 set_family() 契约
# ——QSS/QPalette/图标 checkbox 家族变体/悬浮速度窗随家族一致变化 +
# 样式表缓存失效 + family_changed 信号语义（与 theme_changed 正交）。
# resources.qrc 进 sources 由 AUTORCC 编入（stylesheet() 走 qrc 加载，
# 与主程序同源样式）。自定义 main（QApplication + offscreen 回落，
# 无 gtest_main）。
add_executable(falcon_desktop_theme_tests
    theme_manager_test.cpp
    ../src/utils/theme_manager.cpp
    ../src/widgets/speed_float_widget.cpp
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
        # status_style.hpp 直接引用 <falcon/event_listener.hpp>(桌面主目标
        # 经 falcon_daemon_rpc_client 传递获得,本测试目标不链接故显式补)
        ${CMAKE_CURRENT_SOURCE_DIR}/../../../libs/core/include
)

target_compile_features(falcon_desktop_theme_tests PRIVATE cxx_std_17)

gtest_discover_tests(falcon_desktop_theme_tests
    DISCOVERY_TIMEOUT 30
)

# DownloadPage 多选批量动作回归测试（QApplication 级，todo UI-DL-007）：
# 钉住已完成视图多选契约——视图切换联动选择模式、快照刷新按任务 id

# 保持选择、批量删除只发选中项、全选覆盖全部可见行。自定义 main
# （QApplication + offscreen 回落，无 gtest_main）。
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

# 发现页搜索区控件形态回归（UI-RD-002 差异 9/10/11）：搜索行与大小
# 过滤行同包一张静态卡；排序/单位是 #viewSegmented 分段控件，数据仍由
# 隐藏 QComboBox 承载且双向同步。自定义 main（QApplication + offscreen，
# XDG_CONFIG_HOME 指向临时目录隔离 engines.json 落盘）。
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

# 回收站页控件形态回归（UI-RD-002 006-recycle 屏机器对照）：首列列名
# 「标题」、文件名 DemiBold、页头清空钮 .btn.sm.danger 形态（#trashClearButton）、
# 页头描述随保留天数设置动态生成、行内钮 entryId 契约。自定义 main
# （QApplication + offscreen，XDG_CONFIG_HOME 指向临时目录隔离 QSettings 落盘）。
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

# StatusBar 语义状态徽标回归测试（UI-ELEVATION-001 三轮）：零计数隐藏、
# 非零显示带 ●/计数、chipStatus 四键与 QSS 属性选择器一一对应。
# 自定义 main（QApplication + offscreen 回落）。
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

# MainWindow 里 friend 测试入口由该宏门控（主程序不含）；测试 TU 必须与
# 对象库同宏编译，否则 friend 不可见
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

# DIAG-004 隐私与诊断设置回归：本地策略持久化、报告治理与设置页控件。
# 复用整个桌面窗口库，QSettings/QStandardPaths 隔离到临时目录。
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

# AI 与 MCP 设置区块回归：控件就位、daemon.json 读写补丁（保留其余键）、
# MCP 地址推导、客户端配置预览、密钥密码回显、daemon 未启用状态文案。
# APPDATA/HOME 隔离到临时目录，不碰真实用户配置。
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

# UI-UX-002 资源站与资源搜索回归：设置页四态摘要、启停自动保存、
# 写失败回滚与重试、读失败保留原文件、候选模板确认与发现页返回同步。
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

# UI-UX-003 完成后找文件回归：多段扩展名分类、同名异目录消歧、
# 完成时间排序/做种保留、复制路径与空态两按钮契约。
add_executable(falcon_desktop_completed_file_tests
    completed_file_page_test.cpp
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

# UI-UX-004 设置导航 / 软件更新与关于分屏 / 网络与 MCP 回归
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

# UI-UX-008 上传任务与上传历史空状态回归
add_executable(falcon_desktop_upload_empty_tests
    upload_empty_page_test.cpp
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

# 「发送到其他设备」目标设备选择回归测试（QApplication 级，todo UI-D2D-001）：
# 钉住设计方向——在线可选、离线置灰带原因、空态禁用文案、全量替换后
# 仍在线者保持选中。自定义 main（QApplication + offscreen 回落）。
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

# 签名插件市场权限对话与安装接缝回归测试（PLUGIN-MARKET-001 权限界面）：
# 对话框渲染/授权落盘/取消不授权 + Qt-free 安装服务（本地签名索引经
# MarketIndexBuilder 构建，gate 接缝驱动允许/拒绝）。自定义 main
#（QApplication + offscreen 回落）。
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

# NAS 任务面板与设备签名声明回归测试（todo NAS-014）：声明线协议
#（Ed25519/sha256/单次 nonce，按 daemon 强身份门语义本地验证）+
# 任务面板行为（INasTaskClient 假替身：列表/暂停带 gid/拒绝文案/空态）。
# 自定义 main（QApplication + offscreen 回落）。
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

# 解压引擎测试（archive_extract）：不依赖页面层；libarchive 未接入时
# 引擎代码照常编译，用例按 available() 自跳过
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

# UI-SEND-003：设备间分块传输引擎（docs/design/device-transfer.md）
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

# ClipboardSyncService 测试（UI-SYNC-001，docs/design/device-transfer.md 4e）：
# 各端独立内存剪贴板 + 内存双工管道，开关走真实 LocalStore（XDG_CONFIG_HOME
# 隔离进临时目录）——文本过线 / 开关即停（出向+入向双门）/ 回环抑制 / 上限门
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

# DownloadHistorySyncService 测试（UI-SYNC-002，docs/design/device-transfer.md 4f）：
# 帧往返 / 合并去重（键 (task_id, device)）/ 新者胜 / 来源设备分行 / 开关双向门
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

# DictionarySyncService 测试（UI-SYNC-003，docs/design/device-transfer.md 4g）：
# 真词库增删（墓碑保留行）/ 帧往返含墓碑 / 条目级时钟合并 / 开关双向门 /
# 双端收敛（互推一次词面一致，已删词不复活）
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

# PhraseSyncService 测试（UI-SYNC-004，docs/design/device-transfer.md 4h）：
# 增/改/删生命周期（id 跨修改稳定）/ 帧往返 / 时钟合并三操作 / 传播门
# 关闭保留本机数据 / 两端收敛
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

# LAN-005：局域网资源可见性策略与本地发布/撤权持久化。
# 复用真实 LocalStore（XDG_CONFIG_HOME 隔离到临时目录），不接远程任务控制。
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

# ExtractionService 语义测试（todo F-DL-EXTRACT）：白名单/默认落点/
# 自动解压覆盖优先级 + 同包 busy 防并发（真实 zip 现场造，作业收口
# 走事件循环自旋等待）。自定义 main（QCoreApplication，无 gtest_main）；
# libarchive 未接入时纯语义用例照跑，作业类用例按 available() 自跳过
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

# CloudPage 外部携带上传回归测试（QApplication 级，todo UI-CLOUD-004）：
# 「添加到云盘」链路——挂起 → 连接自动发车 → 完成刷新目录远端结果可见；
# 不支持上传的存储（OSS）保持挂起零 PUT。注入式 StorageService + 回环
# MockHttpServer（storage 包共享基建），不出网。自定义 main（QApplication
# + offscreen 回落，app name 与生产隔离）。
add_executable(falcon_desktop_cloud_page_tests
    cloud_page_test.cpp
    ../src/pages/cloud_page.cpp
    ../src/pages/cloud_page_aux.cpp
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

# NasNodesPage 节点卡「打开目录」回归测试（todo NAS-008）：
# 节点卡 → browse_node_requested 信号 + CloudStorageConfig 换算钉住；
# LocalStore 落盘随 XDG_CONFIG_HOME 进临时目录，与真实配置隔离。
# 自定义 main（QApplication + offscreen 回落，app name 与生产隔离）。
add_executable(falcon_desktop_device_tests
    device_pages_test.cpp
    ../src/pages/device_pages.cpp
    ../src/pages/social_pages.cpp
    ../src/pages/share_records_page.cpp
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

# AccountClient 回环测试（ACC-SRV-004）：QCoreApplication 事件循环 + 真实
# QTcpServer 假 accountd + 真实 QNetworkAccessManager，覆盖注册/会话/资料/
# 设备/换邮箱的 REST 契约与本地凭据落盘。自定义 main（无 gtest_main）。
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
# PLUGCAT-002 远程 catalog trust root 与签名目录浏览测试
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
