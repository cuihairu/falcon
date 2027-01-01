/**
 * @file ui_sandbox.cpp
 * @brief 离屏 UI 截图沙盒(设计验收/视觉回归工具)
 *
 * QT_QPA_PLATFORM=offscreen 下按主窗布局组装真实组件(TopBar/SideBar/
 * 各页面/StatusBar),注入演示任务数据,亮/暗两主题各截一轮 png。
 * 供无 Qt6/无显示环境的机器验收设计效果,也可挂 CI 出视觉快照。
 *
 * 与真实 MainWindow 的差异:不构造 DownloadService(引擎/网络零副作用),
 * 窗口不是 frameless(截图不需要拖动/缩放);组件、布局参数、样式表
 * 与生产完全一致。
 *
 * 用法:
 *   falcon-ui-sandbox [输出目录]                 全矩阵截图(默认 ./ui_shots)
 *   falcon-ui-sandbox --prototype [output_dir]  Main view screenshots (dark, 1120x720):
 *     warm-console-dark.png  = Current production warm-console dark theme
 *     cold-utility-dark.png  = 冷峻工具感变体(对标 Motrix:更深中性底/
 *                              高对比文字/克制 accent)——token 值仅在本次
 *                              沙盒会话内替换(QSS hex 替换 + QPalette 重建),
 *                              生产 theme_tokens/QSS 零改动
 *   falcon-ui-sandbox --redesign [输出目录]      重设计提案全集(todo UI-RD-001):
 *     三方向(warm 迭代 / cold 迭代 / graphite emerald 自由向)× 亮暗 ×
 *     14 功能面 = 84 张(1200 宽);token 仅在沙盒会话内替换,生产零改动
 *   falcon-ui-sandbox --speed-float [输出目录]   悬浮速度窗走查:
 *     亮暗双主题 × 速度三档(0 / 2MB/s / 15MB/s);mid/fast 档喂任务预览
 *     (标题省略 + 暂停/继续钮 + 进度行),idle 档验证无任务占位
 *   falcon-ui-sandbox --preview [输出目录]       文件预览区走查(todo
 *     CI-UI-SANDBOX-001):FilePreviewWidget 四分派类(image/text/video/
 *     pdf)亮暗双主题各截一张;样例当场生成在输出目录,视频样例需 PATH
 *     上有 ffmpeg(无则截缺失文件的静默降级形态,不伪造帧)
 *   falcon-ui-sandbox --cloud-config [输出目录]  Capture the cloud storage
 *     configuration form at the prototype viewport.
 *   falcon-ui-sandbox --cloud-saved-preview [output_dir] Capture saved cloud
 *     connection cards at the prototype viewport using isolated settings.
 *   falcon-ui-sandbox --discovery-engines [output_dir] Capture the expanded
 *     engine section (resource discovery) in both themes at 1120 wide.
 *   falcon-ui-sandbox --real-menu [output_dir] Capture a real native QMenu
 *     popup on a desktop platform (QT_QPA_PLATFORM=windows) to inspect
 *     rounded corners and shadow outside offscreen renders.
 *   falcon-ui-sandbox --real-tray-menu [output_dir] Capture the real native
 *     tray context menu popup to inspect its rounded surface and shadow.
 *
 * @author Falcon Team
 * @date 2026-09-17
 */

#include "sandbox_shell.hpp"
#include "sandbox_previews.hpp"
#include "pages/my_library_page.hpp"

#include <QContextMenuEvent>
#include <QGuiApplication>
#include <QMenu>
#include <QScreen>
#include <QTableWidget>
#include <QTimer>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

int main(int argc, char** argv)
{
    // 必须先于 QApplication;无显示环境下纯软件渲染。Qt 的开发构建会优先
    // 从可执行文件旁的 platforms/ 加载插件；CMake 不会把 qoffscreen 插件
    // 自动复制到该目录（通常只有 qwindowsd.dll），导致 offscreen 初始化
    // 失败。默认明确指向当前 Qt 安装的插件目录，尊重调用者显式覆盖。
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM_PLUGIN_PATH")) {
        const QString plugin_path =
            QDir(QLibraryInfo::path(QLibraryInfo::PluginsPath))
                .filePath(QStringLiteral("platforms"));
        qputenv("QT_QPA_PLATFORM_PLUGIN_PATH", plugin_path.toLocal8Bit());
    }
    // 尊重调用者覆盖：Qt 安装未附带 qoffscreen 时（仅 qwindows），可用
    // QT_QPA_PLATFORM=windows 在真机桌面上截图。
    if (qEnvironmentVariableIsEmpty("QT_QPA_PLATFORM")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
    QApplication app(argc, argv);

    // Match the production app's bundled font setup so offscreen captures
    // render Chinese text with the same glyphs as the actual desktop UI.
    falcon::desktop::install_ui_fonts(app);

    // --prototype <目录>:主视图设计原型两版;否则全矩阵截图
    bool prototype_mode = false;
    bool redesign_mode = false;
    bool speed_float_mode = false;
    bool preview_mode = false;
    bool cloud_config_mode = false;
    bool cloud_saved_preview_mode = false;
    bool discovery_engines_mode = false;
    bool nas_nodes_mode = false;
    bool nas_web_mode = false;
    bool task_detail_mode = false;
    bool add_task_mode = false;
    bool add_node_mode = false;
    bool tray_windows_mode = false;
    bool pair_flow_mode = false;
    bool login_flow_mode = false;
    bool ctx_menus_mode = false;
    bool real_menu_mode = false;
    bool real_tray_menu_mode = false;
    bool airdrop_mode = false;
    bool cross_device_mode = false;
    bool friends_mode = false;
    bool account_mode = false;
    bool share_groups_mode = false;
    bool share_records_mode = false;
    QString out_dir = QStringLiteral("ui_shots");
    const bool ui_next_mode = argc > 1 && qstrcmp(argv[1], "--ui-next") == 0;
    if (ui_next_mode) {
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2]) : QStringLiteral("ui_next_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--prototype") == 0) {
        prototype_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_prototypes");
    } else if (argc > 1 && qstrcmp(argv[1], "--redesign") == 0) {
        redesign_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_redesign");
    } else if (argc > 1 && qstrcmp(argv[1], "--speed-float") == 0) {
        speed_float_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("speed_float_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--preview") == 0) {
        preview_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_preview_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--cloud-config") == 0) {
        cloud_config_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_cloud_config_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--cloud-saved-preview") == 0) {
        cloud_saved_preview_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_cloud_saved_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--discovery-engines") == 0) {
        discovery_engines_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_discovery_engines_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--task-detail") == 0) {
        task_detail_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_task_detail_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--add-task") == 0) {
        add_task_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_add_task_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--add-node") == 0) {
        add_node_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_add_node_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--tray-windows") == 0) {
        tray_windows_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_tray_windows_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--pair-flow") == 0) {
        pair_flow_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_pair_flow_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--login-flow") == 0) {
        login_flow_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_login_flow_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--ctx-menus") == 0) {
        ctx_menus_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_ctx_menus_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--real-menu") == 0) {
        real_menu_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_real_menu_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--real-tray-menu") == 0) {
        real_tray_menu_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_real_tray_menu_shots");
    } else if (argc > 1 && qstrcmp(argv[1], "--airdrop") == 0) {
        airdrop_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_airdrop_shots");
        // 隔空传送页设计为零夹具依赖（设备/记录空态）：隔离配置根，
        // 空态渲染不随本机 LocalStore 残留数据漂移
    } else if (argc > 1 && qstrcmp(argv[1], "--cross-device") == 0) {
        cross_device_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_cross_device_shots");
        // 跨设备页读 LocalStore sync_settings/paired_devices：隔离配置根，
        // 本机卡 + 空态「暂无已配对设备」渲染不随本机残留数据漂移
    } else if (argc > 1 && qstrcmp(argv[1], "--friends") == 0) {
        friends_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_friends_shots");
        // 好友夹具按名去重但好友请求仍会跨轮累积：统一隔离（同 account）
    } else if (argc > 1 && qstrcmp(argv[1], "--account") == 0) {
        account_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_account_shots");
        // 资料/设备/好友/组/记录都存 LocalStore.json：配置根指到输出目录，
        // 夹具不落真实用户配置（须在首个 LocalStore::instance() 前设置）
    } else if (argc > 1 && qstrcmp(argv[1], "--share-groups") == 0) {
        share_groups_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_share_groups_shots");
        // 分享组存 LocalStore.json：配置根指到输出目录（同 account 模式，
        // 须在首个 LocalStore::instance() 前设置）
    } else if (argc > 1 && qstrcmp(argv[1], "--share-records") == 0) {
        share_records_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_share_records_shots");
        // 分享记录存 LocalStore.json：配置根指到输出目录（同 share-groups
        // 模式，须在首个 LocalStore::instance() 前设置）
    } else if (argc > 1 && qstrcmp(argv[1], "--nas-nodes") == 0) {
        nas_nodes_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_nas_nodes_shots");
        // NAS 节点存 LocalStore.json（AppConfigLocation）：把配置根指到
        // 输出目录，夹具节点不落真实用户配置。须在首个 LocalStore::
        // instance() 调用前设置，本分支在 build_shell 之前完成
    } else if (argc > 1 && qstrcmp(argv[1], "--nas-web") == 0) {
        nas_web_mode = true;
        out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                           : QStringLiteral("ui_nas_web_shots");
        // NAS 节点存 LocalStore.json：配置根指到输出目录，夹具节点不落
        // 真实用户配置。须在首个 LocalStore::instance() 调用前设置，本
        // 分支在 build_shell 之前完成
    } else if (argc > 1) {
        out_dir = QString::fromLocal8Bit(argv[1]);
    }
    if (!QDir().mkpath(out_dir)) {
        std::fprintf(stderr, "cannot create output dir: %s\n",
                     qPrintable(out_dir));
        return 1;
    }

    QTemporaryDir config(QDir(out_dir).absoluteFilePath(QStringLiteral(".sandbox-XXXXXX")));
    if (!config.isValid()) return 1;
    qputenv("XDG_CONFIG_HOME", config.path().toUtf8());
    LocalStore::instance(config.path());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config.path());
    app.setOrganizationName(QStringLiteral("FalconTeam"));
    app.setApplicationName(QStringLiteral("Falcon"));

    if (speed_float_mode) return sandbox::capture_speed_float(app, out_dir);
    if (preview_mode) return sandbox::capture_file_preview(app, out_dir);

    if (cloud_saved_preview_mode) {
        QSettings settings;
        settings.beginGroup(QStringLiteral("CloudStorage"));
        settings.beginWriteArray(QStringLiteral("configs"), 2);
        settings.setArrayIndex(0);
        settings.setValue(QStringLiteral("name"), QStringLiteral("Tencent COS"));
        settings.setValue(QStringLiteral("protocol"), QStringLiteral("s3"));
        settings.setValue(QStringLiteral("endpoint"),
                          QStringLiteral("cos.ap-guangzhou.myqcloud.com"));
        settings.setValue(QStringLiteral("region"), QStringLiteral("ap-guangzhou"));
        settings.setArrayIndex(1);
        settings.setValue(QStringLiteral("name"), QStringLiteral("飞牛 NAS · 书房"));
        settings.setValue(QStringLiteral("protocol"), QStringLiteral("webdav"));
        settings.setValue(QStringLiteral("endpoint"),
                          QStringLiteral("192.168.1.20:5005"));
        settings.endArray();
        settings.endGroup();
    }

    ThemeManager theme;

    // Capture the real native tray context menu on a desktop platform so its
    // rounded surface and shadow can be inspected outside offscreen renders.
    if (real_tray_menu_mode) {
        theme.set_theme(ThemeType::Light);
        const QString tray_out_dir = out_dir;
        QDir().mkpath(tray_out_dir);
        // Keep an active native parent away from the popup region so Windows
        // grants foreground rights to the tray menu without overlapping it.
        QWidget anchor;
        anchor.setFixedSize(240, 120);
        anchor.move(20, 20);
        anchor.show();
        anchor.winId();
        TrayMenuHooks hooks;
        hooks.float_policy = []() { return 1; };
        hooks.set_float_policy = [](int) {};
        hooks.set_autostart = [](bool, QString*) { return true; };
        QMenu* menu = build_tray_menu(&anchor, hooks, true, true);
        QTimer::singleShot(200, [&]() { menu->popup(QPoint(360, 120)); });
        QTimer::singleShot(700, [&]() {
            if (auto* screen = QGuiApplication::primaryScreen()) {
                const QRect rect = menu->geometry().adjusted(-24, -24, 24, 24);
                screen->grabWindow(0, rect.x(), rect.y(), rect.width(), rect.height())
                    .save(QDir(tray_out_dir).filePath(QStringLiteral("real-tray-menu.png")));
                menu->grab().save(
                    QDir(tray_out_dir).filePath(QStringLiteral("real-tray-menu-surface.png")));
#ifdef Q_OS_WIN
                const auto hwnd = reinterpret_cast<HWND>(menu->winId());
                wchar_t class_name[128] = {};
                GetClassNameW(hwnd, class_name, 128);
                const auto style = GetClassLongPtrW(hwnd, GCL_STYLE);
                std::fprintf(stderr,
                             "tray menu class=%ls style=0x%lx dropshadow=%d\n",
                             class_name, static_cast<unsigned long>(style),
                             (style & CS_DROPSHADOW) != 0 ? 1 : 0);
                const QFont menu_font = menu->font();
                std::fprintf(stderr,
                             "tray font=%s pixelSize=%d hinting=%d dpr=%.2f "
                             "appHinting=%d\n",
                             qPrintable(menu_font.family()), menu_font.pixelSize(),
                             static_cast<int>(menu_font.hintingPreference()),
                             qApp->devicePixelRatio(),
                             static_cast<int>(qApp->font().hintingPreference()));
#endif
            }
            if (auto* submenu = menu->findChild<QMenu*>(QStringLiteral("trayMenuSub"))) {
                submenu->popup(QPoint(360 + menu->width() - 8, 120 + 320));
            }
        });
        QTimer::singleShot(1100, [&]() {
            if (auto* screen = QGuiApplication::primaryScreen()) {
                if (auto* submenu = menu->findChild<QMenu*>(QStringLiteral("trayMenuSub"))) {
                    if (submenu->isVisible()) {
                        const QRect rect = submenu->geometry().adjusted(-24, -24, 24, 24);
                        screen->grabWindow(0, rect.x(), rect.y(), rect.width(), rect.height())
                            .save(QDir(tray_out_dir)
                                      .filePath(QStringLiteral("real-tray-submenu.png")));
                        submenu->grab().save(QDir(tray_out_dir)
                                                 .filePath(QStringLiteral(
                                                     "real-tray-submenu-surface.png")));
                    }
                    submenu->close();
                }
            }
            menu->close();
            delete menu;
            QApplication::quit();
        });
        return app.exec();
    }

    // --settings-shots <目录>：逐个设置分组截图（行式布局/分隔线/分段器底纹验收）
    if (argc > 1 && qstrcmp(argv[1], "--settings-shots") == 0) {
        const QString out_dir = argc > 2 ? QString::fromLocal8Bit(argv[2])
                                         : QStringLiteral("settings_shots");
        QDir().mkpath(out_dir);
        theme.set_theme(ThemeType::Light);
        auto* page = new SettingsPage;
        page->resize(1120, 720);
        page->show();
        qApp->processEvents();
        int index = 0;
        const auto nav_buttons = page->findChildren<QPushButton*>();
        for (auto* b : nav_buttons) {
            if (!b->isCheckable()) continue;
            b->click();
            qApp->processEvents();
            page->grab().save(out_dir + QStringLiteral("/%1_%2.png")
                                  .arg(index++, 2, 10, QLatin1Char('0')).arg(b->text()));
        }
        return 0;
    }

    Shell shell = build_shell();
    // Size matrix: the 1120x720 prototype viewport and the 960x640 minimum.
    struct SizeCase { int w; int h; const char* tag; };
    const SizeCase size_cases[] = {{1120, 720, "1120"}, {960, 640, "960"}};

    // 添加下载对话框:主窗之外的最高频交互面,此前从未进截图验收
    const auto snap_add_dialog = [&](const QString& name) {
        UrlInfo info;
        info.protocol = UrlProtocol::HTTPS;
        info.original_url = info.decoded_url =
            "https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso";
        info.file_name = "ubuntu-24.04.3-desktop-amd64.iso";
        info.file_size = "5.7 GB";
        info.is_valid = true;
        AddDownloadDialog dialog(info);
        dialog.resize(600, 450);
        dialog.show();
        for (int i = 0; i < 8; ++i) {
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        const QString path = out_dir + "/" + name + ".png";
        if (!dialog.grab().save(path)) {
            std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            return;
        }
        std::printf("saved %s\n", qPrintable(path));
    };

    // 托盘菜单:走 widgets/tray_menu 生产装配代码(与 MainWindow 同一份
    // 项集/文案/图标),空钩子不触发副作用;QMenu 自动继承 qApp 样式表。
    // 旧实现手搓三项(显示主窗口/分隔线/退出)与生产 9 项不符,已弃
    const auto snap_tray_menu = [&](const QString& name) {
        QMenu* menu = build_tray_menu(nullptr, TrayMenuHooks{}, true, true);
        menu->ensurePolished();
        menu->show();
        for (int i = 0; i < 8; ++i) {
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        const QString path = out_dir + "/" + name + ".png";
        if (!menu->grab().save(path)) {
            std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
        } else {
            std::printf("saved %s\n", qPrintable(path));
        }
        menu->hide();
        delete menu;
    };

    shell.download->update_tasks(demo_tasks());

    // Capture the real DownloadPage context menu on a desktop platform so the
    // actual popup surface, icons, and submenu can be inspected outside offscreen.
    if (real_menu_mode) {
        theme.set_theme(ThemeType::Light);
        shell.download->set_view_mode(DownloadViewMode::Downloading);
        shell.download->set_display_style(TaskDisplayStyle::Table);
        shell.root->resize(1120, 720);
        if (auto* side = shell.root->findChild<SideBar*>()) {
            side->activate_page(QStringLiteral("download-card"));
        }
        shell.root->show();
        shell.download->update_tasks(demo_tasks());
        app.processEvents();
        auto* table = shell.download->findChild<QTableWidget*>(QStringLiteral("taskTable"));
        if (!table) return 2;
        QTimer::singleShot(200, [&]() {
            const QPoint cell = table->viewport()->rect().topLeft() + QPoint(60, 20);
            const QPoint global = table->viewport()->mapToGlobal(cell);
            QContextMenuEvent ev(QContextMenuEvent::Mouse, cell, global);
            QApplication::sendEvent(table->viewport(), &ev);
        });
        QTimer::singleShot(600, [&]() {
            if (auto* popup = qApp->activePopupWidget()) {
                if (auto* screen = QGuiApplication::primaryScreen()) {
                    const QRect rect = popup->geometry().adjusted(-20, -20, 20, 20);
                    screen->grabWindow(0, rect.x(), rect.y(), rect.width(), rect.height())
                        .save(QDir(out_dir).filePath(QStringLiteral("real-context-menu.png")));
                }
                popup->close();
            }
            shell.root->close();
            QApplication::quit();
        });
        return app.exec();
    }

    shell.trash->set_entries(demo_trash_entries());
    if (auto* status = shell.root->findChild<StatusBar*>()) {
        status->set_download_speed(15370000);
        status->set_task_counts(2, 1);
        status->hide();
    }
    if (auto* side = shell.root->findChild<SideBar*>()) {
        side->set_rates("14.7 MB/s", "2.33 MB/s");
        side->set_upload_count(5);

        side->set_download_count(4);
    }

    const auto snap = [&](const QString& name) {
        shell.root->show();
        // 布局/样式 polish 与延迟渲染需要若干轮事件循环
        for (int i = 0; i < 8; ++i) {
            app.processEvents();
            app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
        }
        // 本沙盒从不进入 app.exec()：DeferredDelete 事件在同层
        // processEvents() 中不会被投递（仅在返回更低层事件循环或此处
        // 显式冲刷时才清理），网格视图 deleteLater() 摘除的旧卡片会
        // 以孤儿形态残留在截图里——显式冲刷后再抓帧
        app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
        const QString path = out_dir + "/" + name + ".png";
        if (!shell.root->grab().save(path)) {
            std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            return;
        }
        std::printf("saved %s\n", qPrintable(path));
    };

    // Navigate through the real sidebar buttons so page signals and checked state stay in sync.
    const auto nav_tabs = shell.root->findChildren<QPushButton*>("navTab");
    const auto go = [&nav_tabs, &shell](const QString& label) {
        for (auto* button : nav_tabs) {
            if (button->text() == label) {
                shell.root->findChild<SideBar*>()->activate_page(button->property("screen").toString());
                return;
            }
        }
        std::fprintf(stderr, "navigation tab not found: %s\n", qPrintable(label));
    };

    if (ui_next_mode) {
        auto* side = shell.root->findChild<SideBar*>();
        auto* top = shell.root->findChild<TopBar*>();
        auto* uploads = new UploadPage(false);
        auto* history = new UploadPage(true);
        auto examples = demo_tasks();
        examples[0].url = "p2sp://example.invalid/ubuntu.iso";
        examples[0].upload_active = examples[1].upload_active = true;
        examples[0].num_connections = 4;
        examples[0].upload_speed = 786432;
        examples[1].url = "magnet:?xt=urn:btih:example";
        examples[1].num_connections = 2;
        examples[1].upload_speed = 393216;
        examples[5].upload_active = true;
        examples[5].upload_speed = 1258291;
        examples[5].num_connections = 6;
        examples[6].seed_stop_reason = "limit_reached";
        // Visual sandbox sample rows mirror the real protocol connection shape.
        examples[0].num_tracker = 1;
        examples[0].num_seeders = 2;
        examples[0].num_dht = 1;
        examples[0].connection_rows = {
            {"203.0.113.24:51413", "qBittorrent/4.6", "dht", "downloading",
             3145728, 262144, 134217728, 1048576, 0.62},
            {"198.51.100.8:6881", "libtorrent/2.0", "pex", "seed",
             0, 1048576, 0, 41943040, 1.0},
            {"udp://tracker.ubuntu.com:6969", "Tracker", "tracker", "active",
             0, 0, 0, 0, 0.0},
        };
        examples[1].num_tracker = 1;
        examples[1].num_seeders = 1;
        examples[1].num_dht = 1;
        examples[1].connection_rows = {
            {"192.0.2.44:6881", "Falcon/0.1.0", "dht", "downloading",
             1048576, 0, 52428800, 0, 0.31},
            {"udp://tracker.opentrackr.org:1337", "Tracker", "tracker", "active",
             0, 0, 0, 0, 0.0},
        };
        for (int i = 0; i < 2; ++i) {
            auto copy = examples[5];
            copy.id = 10 + i;
            copy.output_path = i ? "dataset-sample.zip" : "blender-4.3-windows-x64.zip";
            copy.upload_active = false;
            copy.upload_speed = 0;
            copy.num_connections = 0;
            examples.push_back(copy);
        }
        shell.download->update_tasks(examples);
        uploads->set_tasks(examples);
        history->set_tasks(examples);
        auto* stats = new DownloadStatsPage;
        auto historical = examples;
        for (int i = 0; i < 7; ++i) {
            auto task = examples[i];
            task.status = falcon::TaskStatus::Completed;
            task.completed_at = QDateTime::currentSecsSinceEpoch() - i * 86400;
            task.total_bytes = quint64(512 + ((i * 853) % 2000)) * 1024 * 1024;
            historical.push_back(task);
        }
        stats->set_tasks(historical);
        auto* library = new LibraryPage;
        auto* messages = new MessagesPage;
        QObject::connect(messages, &MessagesPage::unread_changed, top, &TopBar::set_unread_count);
        QObject::connect(messages, &MessagesPage::unread_changed, side, &SideBar::set_unread_count);
        QObject::connect(library, &LibraryPage::counts_changed, side, [side](int following, int favorites) {
            side->set_count("following", following);
            side->set_count("favorites", favorites);
        });
        QSettings data;
        const QString base = "library/guest/";
        data.setValue(base + "following", QStringList{"100101", "100086"});
        data.setValue(base + "stars", QStringList{"ubuntu", "kit"});
        data.setValue(base + "bio", "记录常用的开源工具和使用笔记。");
        QVariantList items;
        const auto resource = [&items](QString id, QString name, QString author, QString title,
                                       QString type, QString intro) {
            items.append(QVariantMap{{"id", id}, {"name", name}, {"author", author}, {"title", title},
                {"state", "published"}, {"listed", true}, {"description", intro}, {"category", type},
                {"url", "https://example.invalid/" + id}, {"date", "2026-12-18"}});
        };
        resource("ubuntu", "zhang", "100086", "Ubuntu 24.04 LTS 桌面版.iso", "操作系统", "适用于 64 位电脑的长期支持版，包含系统安装说明。");
        resource("kit", "chen", "100101", "Blender 创作工具.zip", "开发工具", "用于建模、材质和渲染的桌面工具。");
        resource("debian", "zhang", "100086", "Debian 服务器安装镜像.iso", "操作系统", "精简网络安装镜像，安装过程中需要联网获取软件包。");
        resource("manual", "Falcon 用户", "", "Falcon 使用手册.pdf", "文档", "包含下载任务、上传限速和局域网传送的操作说明。");
        data.setValue(base + "items", items);
        auto& store = LocalStore::instance();
        auto profile = store.profile();
        profile.logged_in = true;
        profile.nickname = "Falcon 用户";
        store.save_profile(profile);
        store.add_friend({"100086", "zhang", 2});
        store.add_friend({"100101", "chen", 1});
        store.add_friend_request({"100111", "lin", "通过匹配码请求添加"});
        store.add_share_group({"group1", "家庭共享", {"100086", "100101"}, 3});
        store.add_share_record({"record1", "项目资料.zip", "zhang", "好友直传", "completed", "156 MB", QDateTime::currentSecsSinceEpoch()});
        store.add_paired_device({"laptop", "我的 MacBook", "macOS"});
        store.add_paired_device({"phone", "书房手机", "iOS"});
        NasNode node;
        node.id = "test-nas";
        node.name = "书房 NAS";
        node.protocol = "WebDAV";
        node.endpoint = "https://example.invalid";
        store.add_nas_node(node);
        const QList<QPair<QString, QWidget*>> pages = {
            {"catalog", library}, {"resource", library}, {"share-management", library},
            {"following", library}, {"favorites", library}, {"profile", library},
            {"messages", messages}, {"nearby", new NearbyPage},
            {"download-card", shell.download}, {"download-table", shell.download},
            {"completed", shell.download}, {"recycle", shell.trash}, {"uploading", uploads},
            {"upload-history", history}, {"download-stats", stats},
            {"discovery", shell.stack->widget(2)}, {"sniff", shell.stack->widget(5)}, {"cloud", shell.cloud},
            {"settings", shell.stack->widget(4)},
            {"my-library", new proto::MyLibraryPage(nullptr, config.path())},
            {"cross-device", new proto::CrossDevicePage},
            {"nas-nodes", new proto::NasNodesPage}, {"nas-web", new proto::NasWebPage},
            {"airdrop", new proto::AirdropPage}, {"account", new proto::AccountPage},
            {"friends", new proto::FriendsPage}, {"share-groups", new proto::ShareGroupsPage},
            {"share-records", new proto::ShareRecordsPage}
        };
        for (const auto& page : pages) {
            if (shell.stack->indexOf(page.second) < 0) shell.stack->addWidget(page.second);
        }
        for (auto mode : {ThemeType::Light, ThemeType::Dark}) {
            const bool light = mode == ThemeType::Light;
            theme.set_theme(mode);
            shell.root->resize(light ? QSize(1120, 720) : QSize(960, 640));
            for (const auto& pair : pages) {
                const auto& key = pair.first;
                const bool signed_in = key == "account" || key == "friends" || key == "messages" || key == "profile";
                top->set_account_state(true, signed_in);
                side->set_signed_in(signed_in);
                if (pair.second == library) {
                    library->open(key == "resource" ? "catalog" : key);
                    if (key == "resource") {
                        shell.stack->setCurrentWidget(library);
                        QApplication::processEvents();
                        for (auto* button : library->findChildren<QPushButton*>()) {
                            if (button->text() == "详情" && button->isVisibleTo(library)) { button->click(); break; }
                        }
                    }
                }
                if (pair.second == messages) {
                    messages->reset();
                    messages->set_contacts({{"100086", "zhang", true}, {"100098", "wang", false}, {"100101", "chen", true}});
                    messages->receive("100086", "你上次提到的镜像找到了吗？");
                    messages->receive("100101", "分享权限已更新。");
                }
                side->select_page(key == "catalog" || key == "resource" ? "discovery" :
                                  key == "download-table" || key == "download-stats" ? "download-card" :
                                  key == "nas-web" ? "nas-nodes" : key);
                if (pair.second == shell.download) {
                    shell.download->set_view_mode(key == "completed" ? DownloadViewMode::Completed
                                                                     : DownloadViewMode::Downloading);
                    shell.download->set_display_style(key == "download-card" ? TaskDisplayStyle::Grid
                                                                              : TaskDisplayStyle::Table);
                }
                shell.stack->setCurrentWidget(pair.second);
                if (pair.second == messages) {
                    messages->findChild<QPlainTextEdit*>()->setPlainText("找到了，晚些时候发给你。");
                    for (auto* button : messages->findChildren<QPushButton*>())
                        if (button->text() == "发送") button->click();
                    messages->receive("100086", "晚些时候可以发我那个文件吗？");
                }
                if (QApplication::focusWidget()) QApplication::focusWidget()->clearFocus();
                snap(key + (light ? "" : "-dark"));
            }
        }
        delete shell.root;
        return 0;
    }

    if (cloud_config_mode) {
        shell.root->resize(1120, 720);
        theme.set_theme(ThemeType::Light);
        go(QStringLiteral("云盘空间"));
        bool opened = false;
        for (auto* button : shell.cloud->findChildren<QPushButton*>()) {
            if (button->text() == QStringLiteral("添加云存储")) {
                button->click();
                opened = true;
                break;
            }
        }
        if (!opened) {
            std::fprintf(stderr, "cloud storage action was not found\n");
            delete shell.root;
            return 1;
        }
        snap(QStringLiteral("cloud_config_light_1120"));
        shell.root->resize(960, 640);
        snap(QStringLiteral("cloud_config_light_960"));
        delete shell.root;
        return 0;
    }

    if (cloud_saved_preview_mode) {
        shell.root->resize(1120, 720);
        theme.set_theme(ThemeType::Light);
        go(QStringLiteral("云盘空间"));
        snap(QStringLiteral("cloud_saved_light_1120"));
        shell.root->resize(960, 640);
        snap(QStringLiteral("cloud_saved_light_960"));
        delete shell.root;
        return 0;
    }

    if (discovery_engines_mode) {
        // 引擎折叠区展开态走查(UI-RD-002 差异 13):点摘要行展开,亮暗各一张。
        // 主题切换后「折叠再展开」一次,让箭头 pixmap 按当前主题色重绘
        // (icons::themed 取调用时刻的主题 token)。
        shell.root->resize(1120, 720);
        go(QStringLiteral("资源搜索"));
        auto* engines_summary =
            shell.root->findChild<QPushButton*>(QStringLiteral("engineSummary"));
        if (engines_summary == nullptr) {
            std::fprintf(stderr, "engine summary row was not found\n");
            delete shell.root;
            return 1;
        }
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        for (int i = 0; i < 2; ++i) {
            theme.set_theme(themes[i]);
            // 第一轮从折叠态单击展开；第二轮先收起再展开，使箭头按暗色重绘
            const int clicks = i == 0 ? 1 : 2;
            for (int c = 0; c < clicks; ++c) {
                engines_summary->click();
                app.processEvents();
            }
            // 展开在 toggled 处理器里同步 activate+重排，抓帧前仍要把布局
            // 事件跑完，否则截图停在过渡帧
            for (int k = 0; k < 8; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
            snap(QStringLiteral("discovery_engines_") + QString::fromLatin1(tags[i])
                 + QStringLiteral("_1120"));
        }
        delete shell.root;
        return 0;
    }

    if (nas_nodes_mode) {
        // NAS 与路由页走查(UI-RD-002 差异 19/20/21):节点卡 .tag 软底徽标
        // + .n-ico 主题图标 + .n-foot 卡内操作行,亮暗各一张。节点卡图标
        // 位图取调用时刻主题 token,切主题后 refresh() 重建再抓帧。
        LocalStore& store = LocalStore::instance();
        for (const NasNode& node : store.nas_nodes()) {
            store.remove_nas_node(node.id);
        }
        auto demo_node = [](const char* id, const char* name,
                            const char* protocol, const char* endpoint,
                            const QStringList& caps, bool online) {
            NasNode n;
            n.id = QString::fromLatin1(id);
            n.name = QString::fromUtf8(name);
            n.protocol = QString::fromLatin1(protocol);
            n.endpoint = QString::fromLatin1(endpoint);
            n.added_at = 1760000000;
            n.capabilities = caps;
            n.online = online;
            return n;
        };
        store.add_nas_node(demo_node("fnos", "飞牛 NAS · 书房", "WebDAV",
                                     "http://192.168.1.20:5005",
                                     QStringList() << "SMB3" << "原生包", true));
        store.add_nas_node(demo_node("openwrt", "OpenWrt 路由", "FalconDaemon",
                                     "http://192.168.1.1:6800",
                                     QStringList() << "Samba" << "原生包", true));
        store.add_nas_node(demo_node("syno", "群晖 DS220+", "SFTP",
                                     "http://192.168.1.30:22",
                                     QStringList() << "WebDAV" << "SFTP", false));
        auto* nas = new proto::NasNodesPage(
            nullptr, QSharedPointer<StorageService>::create());
        nas->resize(1120, 720);
        nas->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        nas->refresh();
        pump(8);
        nas->grab().save(out_dir + "/nas_nodes_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/nas_nodes_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        nas->refresh();
        pump(8);
        nas->grab().save(out_dir + "/nas_nodes_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/nas_nodes_dark_1120.png"));
        delete nas;
        return 0;
    }

    if (nas_web_mode) {
        // NAS Web 管理页走查(ui-next nas-web, UI-RD-002):生产形态=
        // 本地预览(节点/配对统计 + 节点表 + 打开真实控制台钮),亮暗各
        // 一张。夹具节点与 --nas-nodes 同套,配对设备留空(隔离配置
        // 确定性),不点击打开控制台钮(QDesktopServices 无副作用)。
        LocalStore& store = LocalStore::instance();
        for (const NasNode& node : store.nas_nodes()) {
            store.remove_nas_node(node.id);
        }
        auto demo_node = [](const char* id, const char* name,
                            const char* protocol, const char* endpoint,
                            const QStringList& caps, bool online) {
            NasNode n;
            n.id = QString::fromLatin1(id);
            n.name = QString::fromUtf8(name);
            n.protocol = QString::fromLatin1(protocol);
            n.endpoint = QString::fromLatin1(endpoint);
            n.added_at = 1760000000;
            n.capabilities = caps;
            n.online = online;
            return n;
        };
        store.add_nas_node(demo_node("fnos", "飞牛 NAS · 书房", "WebDAV",
                                     "http://192.168.1.20:5005",
                                     QStringList() << "SMB3" << "原生包", true));
        store.add_nas_node(demo_node("openwrt", "OpenWrt 路由", "FalconDaemon",
                                     "http://192.168.1.1:6800",
                                     QStringList() << "Samba" << "原生包", true));
        store.add_nas_node(demo_node("syno", "群晖 DS220+", "SFTP",
                                     "http://192.168.1.30:22",
                                     QStringList() << "WebDAV" << "SFTP", false));
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        auto* nas_web = new proto::NasWebPage(nullptr);
        nas_web->resize(1120, 720);
        nas_web->show();
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            nas_web->refresh();
            pump(8);
            nas_web->grab().save(out_dir + "/nas_web_" + QString::fromLatin1(tags[t])
                                              + "_1120.png");
            std::printf("saved nas_web_%s_1120\n", tags[t]);
        }
        delete nas_web;
        return 0;
    }

    if (task_detail_mode) {
        // 任务详情弹层走查(024-task-detail):副标题 名字·状态·速度·剩余,
        // 数量格人类可读 + 百分比,底部「完成」主色。夹具对齐原型屏21
        // 量级(400 MB / 47.3 MB 已下载 / 2.7 MB/s → 12% / 剩余 2分11秒)。
        // 校验格展示的是结果快照(通过/失败),下载中无结果 → 「—」,
        // 原型「校验中」是进行时形态,快照模型暂无此状态。
        falcon::daemon::rpc::TaskSnapshot snapshot;
        snapshot.url = "https://example.com/UGitSetup(1).exe";
        snapshot.output_path = "/home/user/Downloads/UGitSetup(1).exe";
        snapshot.status = falcon::TaskStatus::Downloading;
        snapshot.total_bytes = 419430400;      // 400 MB
        snapshot.downloaded_bytes = 49593139;  // ≈47.3 MB
        snapshot.speed = 2831155;              // ≈2.7 MB/s
        proto::TaskDetailDialog dialog(snapshot, nullptr);
        dialog.resize(560, 420);
        dialog.show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        pump(8);
        dialog.grab().save(out_dir + "/task_detail_light_560.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/task_detail_light_560.png"));
        theme.set_theme(ThemeType::Dark);
        pump(8);
        dialog.grab().save(out_dir + "/task_detail_dark_560.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/task_detail_dark_560.png"));
        return 0;
    }

    if (add_task_mode) {
        // 添加下载任务弹层走查(ui-next add-task, UI-RD-002):hero 标题+
        // 副行、URL 组(协议小字+输入)、保存组(文件名/路径+浏览)、高级组
        // (连接数/做种份额比/做种时长 不限时/User Agent/Referer/Cookies),
        // 底部 取消/开始下载。夹具=原型演示 URL 的解析态(剪贴板/IPC 直达
        // 路径,URL 只读展示、文件名/路径/参数全默认值),亮暗各一张。
        // 主题必须先于弹层构造套用:QSS 度量(sizeHint 的 QSS 盒)只在
        // 部件按带样式的 style polish 后生效,构造期测量才真实——生产
        // 程序启动即套主题,沙盒此处先行对齐(曾因无样式构造测得 586,
        // 首拍后套样式内容胀到 670,Referer/Cookies 被裁)。
        theme.set_theme(ThemeType::Light);
        const UrlInfo info = UrlDetector::parse_url(QStringLiteral(
            "https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso"));
        AddDownloadDialog dialog(info, nullptr);
        dialog.show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        // 走查需全内容入镜(对齐原型整弹层形态):offscreen 虚拟屏只有
        // 720 高,构造期按屏幕钳高(setMaximumHeight+resize)弹层进滚动
        // 态、Referer/Cookies 行被裁。此处解除钳制后按 内容高+主边距+
        // 间距+页脚 重新撑高(公式镜像 add_download_dialog.cpp 构造期;
        // 高度取 sizeHint/minimumSizeHint 较大者,QSS 盒只在
        // minimumSizeHint 里,与构造期同口径)。resize 后必须再泵:
        // widgetResizable 的内容几何是异步 LayoutRequest,不泵就 grab
        // 会拿到旧布局(首拍即中)。
        dialog.setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        auto* dialog_scroll = dialog.findChild<QScrollArea*>();
        auto* dialog_start = dialog.findChild<QPushButton*>("primaryButton");
        if (dialog_scroll && dialog_scroll->widget() && dialog_start) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 18 * 2 + 14
                                    + dialog_start->sizeHint().height();
            dialog.resize(560, full_height);
            pump(8);
        }
        dialog.grab().save(out_dir + "/add_task_light.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_task_light.png"));
        theme.set_theme(ThemeType::Dark);
        pump(8);
        // 暗色重套样式后度量可能随 repolish 再变:同口径再撑一次
        if (dialog_scroll && dialog_scroll->widget() && dialog_start) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 18 * 2 + 14
                                    + dialog_start->sizeHint().height();
            if (dialog.height() < full_height) {
                dialog.resize(560, full_height);
                pump(8);
            }
        }
        dialog.grab().save(out_dir + "/add_task_dark.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_task_dark.png"));
        return 0;
    }

    if (add_node_mode) {
        // 添加存储节点弹层走查(ui-next add-node, UI-RD-002):hero 标题+
        // 副行、预设组(预设钮行 + 连接参数组(名称/协议/Endpoint/AK/
        // SK/区域 Bucket 网格),底部 取消/测试连接(ghost)/保存配置
        // (primary)。夹具=自定义空态(原型演示同态,预设行 7 枚生产预设),
        // 主题先于弹层构造套用(QSS 度量 polish 依赖,同 add-task 教训),
        // 全内容入镜故解除构造期 560x480 钳制后按内容高重撑。亮暗各一张。
        theme.set_theme(ThemeType::Light);
        proto::AddNodeDialog dialog(nullptr);
        dialog.show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        dialog.setMaximumSize(QWIDGETSIZE_MAX, QWIDGETSIZE_MAX);
        auto* dialog_scroll = dialog.findChild<QScrollArea*>();
        auto* dialog_save = dialog.findChild<QPushButton*>("primaryButton");
        if (dialog_scroll && dialog_scroll->widget() && dialog_save) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 20 * 2 + 12
                                    + dialog_save->sizeHint().height();
            dialog.resize(560, full_height);
            pump(8);
        }
        dialog.grab().save(out_dir + "/add_node_light.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_node_light.png"));
        theme.set_theme(ThemeType::Dark);
        pump(8);
        if (dialog_scroll && dialog_scroll->widget() && dialog_save) {
            const int content_hint = qMax(
                dialog_scroll->widget()->sizeHint().height(),
                dialog_scroll->widget()->minimumSizeHint().height());
            const int full_height = content_hint + 20 * 2 + 12
                                    + dialog_save->sizeHint().height();
            if (dialog.height() < full_height) {
                dialog.resize(560, full_height);
                pump(8);
            }
        }
        dialog.grab().save(out_dir + "/add_node_dark.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/add_node_dark.png"));
        return 0;
    }

    if (login_flow_mode) {
        // 登录/编辑资料两弹层走查(ui-next login / edit-profile,
        // UI-RD-002):初始态弹层各一张(登录=空输入;编辑资料=隔离配置
        // 默认资料,夹具确定性),亮暗各两。
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            const QString tag = QString::fromLatin1(tags[t]);

            AccountClient client;
            proto::LoginDialog login;
            login.set_account_client(&client);
            login.show();
            pump(8);
            login.grab().save(out_dir + "/login_" + tag + ".png");
            std::printf("saved login_%s\n", tags[t]);

            proto::EditProfileDialog profile;
            profile.show();
            pump(8);
            profile.grab().save(out_dir + "/edit_profile_" + tag + ".png");
            std::printf("saved edit_profile_%s\n", tags[t]);
        }
        return 0;
    }

    if (pair_flow_mode) {
        // 传送码两弹层走查(ui-next show-code / pair-code, UI-RD-002):
        // ① ShowCodeDialog(注入 provider 固定码,免本地码库随机)②
        // PairCodeDialog 扫码档 ③ PairCodeDialog 手输档(点分段第二钮,
        // 同生产 set_manual_mode 路径)。亮暗各三张。
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            const QString tag = QString::fromLatin1(tags[t]);

            // ① 展示传送码:provider 注入固定码 + 刷新,倒计时定格满值
            {
                proto::ShowCodeDialog show_code;
                show_code.set_code_provider(
                    [](QString*) { return QStringLiteral("482 913"); });
                show_code.refresh_code();
                show_code.show();
                pump(8);
                show_code.grab().save(out_dir + "/show_code_" + tag + ".png");
                std::printf("saved show_code_%s\n", tags[t]);
            }

            // ②③ 配对弹层两档
            proto::PairCodeDialog pair_code;
            pair_code.show();
            pump(8);
            pair_code.grab().save(out_dir + "/pair_code_scan_" + tag + ".png");
            std::printf("saved pair_code_scan_%s\n", tags[t]);
            auto buttons =
                pair_code.findChildren<QPushButton*>(QStringLiteral("viewSegmentButton"));
            if (buttons.size() == 2) {
                buttons.at(1)->click();
                pump(6);
            }
            pair_code.grab().save(out_dir + "/pair_code_manual_" + tag + ".png");
            std::printf("saved pair_code_manual_%s\n", tags[t]);
        }
        return 0;
    }

    if (tray_windows_mode) {
        // Windows 系统托盘走查(ui-next tray-windows, UI-RD-002):三块——
        // ① 托盘右键菜单(走 widgets/tray_menu 生产装配,两勾选项均勾选
        // 以显勾形态)② 图标状态四态(widgets/tray_status:空闲/下载中/
        // 暂停/有完成,徽标蓝/琥珀/绿,空闲无徽标)③ 悬浮速度窗两态
        // (setCompact 胶囊 ↔ 详情卡,同 --speed-float 喂数惯例)。亮暗各一套。
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        const auto pump = [&app](int rounds) {
            for (int i = 0; i < rounds; ++i) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            const QString tag = QString::fromLatin1(tags[t]);

            // ① 托盘右键菜单:生产装配同一份代码,空钩子不触发副作用
            QMenu* tray_menu = build_tray_menu(nullptr, TrayMenuHooks{},
                                               true, true);
            tray_menu->ensurePolished();
            tray_menu->show();
            pump(8);
            tray_menu->grab().save(out_dir + "/tray_menu_" + tag + ".png");
            std::printf("saved tray_menu_%s\n", tags[t]);
            tray_menu->hide();
            delete tray_menu;

            // ② 图标状态四态
            {
                QFrame panel;
                panel.setObjectName("trayIconPanel");
                panel.setStyleSheet(
                    QStringLiteral(
                        "QFrame#trayIconPanel{background:%1;border:1px solid %2;}"
                        "QLabel{background:transparent;border:none;}")
                        .arg(t == 0 ? QStringLiteral("#f6f4f1")
                                    : QStringLiteral("#16120f"),
                             t == 0 ? QStringLiteral("#dcd7d1")
                                    : QStringLiteral("#3a3129")));
                auto* row = new QHBoxLayout(&panel);
                row->setContentsMargins(16, 14, 16, 14);
                row->setSpacing(20);
                const struct {
                    TrayActivity activity;
                    const char* label;
                } states[] = {
                    {TrayActivity::Idle, "空闲"},
                    {TrayActivity::Downloading, "下载中"},
                    {TrayActivity::Paused, "暂停"},
                    {TrayActivity::Completed, "有完成"},
                };
                for (const auto& st : states) {
                    auto* cell = new QVBoxLayout();
                    auto* icon = new QLabel();
                    icon->setPixmap(tray_icon(st.activity, 40).pixmap(40, 40));
                    auto* label = new QLabel(QString::fromUtf8(st.label));
                    label->setAlignment(Qt::AlignHCenter);
                    label->setStyleSheet(QStringLiteral(
                        "color:%1;font-size:11px;background:transparent;")
                        .arg(t == 0 ? QStringLiteral("#57534e")
                                    : QStringLiteral("#a8a29e")));
                    cell->addWidget(icon);
                    cell->addWidget(label);
                    cell->addStretch(1);
                    row->addLayout(cell);
                }
                panel.resize(360, 96);
                panel.show();
                pump(6);
                panel.grab().save(out_dir + "/tray_icons_" + tag + ".png");
                std::printf("saved tray_icons_%s\n", tags[t]);
            }

            // ③ 悬浮速度窗两态
            for (const bool compact : {true, false}) {
                SpeedFloatWidget float_widget;
                float_widget.apply_theme(themes[t]);
                float_widget.setCompact(compact);
                float_widget.set_show_active_tasks(true);
                float_widget.set_show_total_progress(true);
                SpeedFloatWidget::Stats st;
                st.download_speed = compact ? 3880000 : 15310000;
                st.upload_speed = 1258291;
                st.active_tasks = 4;
                st.overall_progress = 0.57;
                float_widget.update_stats(st);
                SpeedFloatWidget::TaskPreview tp;
                tp.has_task = true;
                tp.task_id = 1;
                tp.running = true;
                tp.url = QStringLiteral("https://cdn.example.com/media/ubuntu-24.04.3-desktop-amd64.iso");
                tp.file_name = QStringLiteral("ubuntu-24.04.3-desktop-amd64.iso");
                tp.directory = QStringLiteral("/home/user/Downloads");
                tp.progress = 0.57;
                float_widget.update_task_preview(tp);
                float_widget.show();
                pump(8);
                const QString name =
                    out_dir + "/speed_float_" + (compact ? "compact" : "card")
                    + "_" + tag + ".png";
                float_widget.grab().save(name);
                std::printf("saved %s\n", qPrintable(name));
            }
        }
        return 0;
    }

    if (ctx_menus_mode) {
        // 右键菜单两屏走查(ui-next task-context-menu / completed-context-menu,
        // UI-RD-002):装配/exec 分离的 build_task_context_menu 直接返回 QMenu,
        // show + 泵事件后抓帧——下载中单选菜单(暂停下载/彻底删除置灰)、
        // 已完成单选菜单(打开文件/重命名/全选)、已完成多选批量菜单
        // (全选/取消全选/删除选中),亮暗各三张。QMenu 继承 qApp 样式表
        // (同托盘菜单抓帧惯例),主题切换后重建菜单。
        auto* page = new DownloadPage(nullptr);
        page->set_display_style(TaskDisplayStyle::Table);
        page->resize(1120, 720);
        page->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        auto* table = page->findChild<QTableWidget*>("taskTable");
        const auto row_of = [table](std::uint64_t id) -> int {
            for (int row = 0; row < table->rowCount(); ++row) {
                auto* item = table->item(row, 0);
                if (item && item->data(Qt::UserRole).toULongLong() == id) {
                    return row;
                }
            }
            return -1;
        };
        const auto snap_menu = [&](QMenu* menu, const QString& name) {
            if (!menu) {
                std::fprintf(stderr, "no menu for %s\n", qPrintable(name));
                return;
            }
            menu->ensurePolished();
            menu->show();
            pump(8);
            const QString path = out_dir + "/" + name + ".png";
            if (!menu->grab().save(path)) {
                std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            } else {
                std::printf("saved %s\n", qPrintable(path));
            }
            menu->hide();
            delete menu;
        };
        const auto snap_trio = [&](const QString& tag) {
            // 下载中单选:任务 1(Downloading;视图过滤掉 Completed 行)
            page->set_view_mode(DownloadViewMode::Downloading);
            page->update_tasks(demo_tasks());
            pump(8);
            snap_menu(page->build_task_context_menu(row_of(1)),
                      "task_ctx_menu_" + tag);
            // 已完成单选:任务 4(视图过滤后仅 4/6/7 三行)
            page->set_view_mode(DownloadViewMode::Completed);
            pump(8);
            snap_menu(page->build_task_context_menu(row_of(4)),
                      "completed_ctx_menu_" + tag);
            // 已完成多选:选中 4/6 两行命中批量菜单
            table->selectionModel()->select(
                table->model()->index(row_of(4), 0),
                QItemSelectionModel::Select | QItemSelectionModel::Rows);
            table->selectionModel()->select(
                table->model()->index(row_of(6), 0),
                QItemSelectionModel::Select | QItemSelectionModel::Rows);
            snap_menu(page->build_task_context_menu(row_of(4)),
                      "completed_ctx_batch_" + tag);
            table->selectionModel()->clearSelection();
        };
        page->update_tasks(demo_tasks());
        pump(8);
        theme.set_theme(ThemeType::Light);
        snap_trio("light_1120");
        theme.set_theme(ThemeType::Dark);
        snap_trio("dark_1120");
        delete page;
        return 0;
    }

    if (airdrop_mode) {
        // 隔空传送页走查(UI-RD-002 airdrop 屏):发送双卡 .a-ico 图标盘 +
        // 尾端 chevron、好友信息卡文案、接收方/传送/最近传送三节,亮暗各一张。
        // airdrop 页无边夹具依赖(设备/记录为空态),theme 切换后 refresh()
        // 重建位图图标(action_card/node_card 均为调用时刻主题位图)。
        auto* airdrop = new proto::AirdropPage();
        airdrop->resize(1120, 720);
        airdrop->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        airdrop->refresh();
        pump(8);
        airdrop->grab().save(out_dir + "/airdrop_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/airdrop_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        airdrop->refresh();
        pump(8);
        airdrop->grab().save(out_dir + "/airdrop_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/airdrop_dark_1120.png"));
        delete airdrop;
        return 0;
    }

    if (cross_device_mode) {
        // 跨设备页走查(UI-RD-002 cross-device 屏):同步内容节(5 开关) +
        // 我的设备节(本机卡 + 已配对卡 + 三步 flow) + 隔空传送节(双卡
        // .a-ico 图标盘 + 尾端 chevron)。本机卡 foot 为生产真值(码按需
        // 生成,不摆假码),亮暗各一张。
        auto* cross = new proto::CrossDevicePage();
        // 原型 cross-device 屏是长文档(页头 + 通知 + 同步内容 + 我的设备
        // + 隔空传送 四块):主档同 1120×720 视口口径(与各轮一致),另出
        // 一张同宽拉高的全内容档——双卡落在 720 折下,不拉高无从核对;
        // 宽度不变则布局不变,滚动位置恒 0,拉高只是同屏多露内容。
        cross->resize(1120, 720);
        cross->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        const ThemeType themes[] = {ThemeType::Light, ThemeType::Dark};
        const char* tags[] = {"light", "dark"};
        for (int t = 0; t < 2; ++t) {
            theme.set_theme(themes[t]);
            cross->refresh();
            pump(8);
            cross->resize(1120, 720);
            pump(8);
            const QString main =
                out_dir + "/cross_device_" + QString::fromLatin1(tags[t])
                + "_1120.png";
            cross->grab().save(main);
            std::printf("saved %s\n", qPrintable(main));
            cross->resize(1120, 1240);
            pump(8);
            const QString full =
                out_dir + "/cross_device_" + QString::fromLatin1(tags[t])
                + "_1120x1240.png";
            cross->grab().save(full);
            std::printf("saved %s\n", qPrintable(full));
        }
        delete cross;
        return 0;
    }

    if (friends_mode) {
        // 好友页走查(UI-RD-002 friends 屏):.avatar 首字母头像盘、
        // .friend-row(.btn.sm 行内钮 + 行分隔线末行免除)、节头两行
        // (h3 + tiny 副行),亮暗各一张。夹具对齐原型演示数据
        // (lin 请求 + zhang/wang/chen 三好友)。
        LocalStore& store = LocalStore::instance();
        for (const Friend& item : store.friends()) {
            store.remove_friend(item.id);
        }
        for (const FriendRequest& request : store.friend_requests()) {
            store.resolve_friend_request(request.id, false);
        }
        FriendRequest req;
        req.id = QStringLiteral("req-lin");
        req.name = QStringLiteral("lin");
        req.message = QStringLiteral("通过匹配码请求添加");
        req.created_at = 1760000000;
        store.add_friend_request(req);
        const auto demo_friend = [](const char* id, const char* name,
                                    int devices, const char* note) {
            Friend item;
            item.id = QString::fromLatin1(id);
            item.name = QString::fromUtf8(name);
            item.device_count = devices;
            item.note = QString::fromUtf8(note);
            item.added_at = 1760000000;
            return item;
        };
        store.add_friend(demo_friend("fr-zhang", "zhang", 2,
                                     "最近传送 3 天前"));
        store.add_friend(demo_friend("fr-wang", "wang", 1,
                                     "最近传送 昨天"));
        store.add_friend(demo_friend("fr-chen", "chen", 3,
                                     "在 1 个分享组中"));
        auto* friends = new proto::FriendsPage();
        friends->resize(1120, 720);
        friends->show();
        const auto pump = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump(8);
        theme.set_theme(ThemeType::Light);
        friends->refresh();
        pump(8);
        friends->grab().save(out_dir + "/friends_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/friends_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        friends->refresh();
        pump(8);
        friends->grab().save(out_dir + "/friends_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/friends_dark_1120.png"));
        delete friends;
        return 0;
    }

    if (account_mode) {
        // 账号页走查(UI-RD-002 account 屏):.avatar.lg 资料头像、
        // .profile-stats 纯文本统计列、.flow .step 三段芯片步,亮暗各一张。
        // 夹具对齐原型演示数据量级(3 设备/3 好友/2 组/12 记录)。
        LocalStore& store = LocalStore::instance();
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("Falcon 用户");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        for (int i = 0; i < 3; ++i) {
            PairedDevice device;
            device.id = QStringLiteral("dev-%1").arg(i);
            device.name = QStringLiteral("我的设备 %1").arg(i + 1);
            device.platform = QStringLiteral("linux");
            device.code = QStringLiteral("60%1 42%1").arg(i);
            device.paired_at = 1760000000;
            device.online = i == 0;
            store.add_paired_device(device);
        }
        const char* friend_names[] = {"zhang", "wang", "chen"};
        for (int i = 0; i < 3; ++i) {
            Friend item;
            item.id = QStringLiteral("fr-%1").arg(i);
            item.name = QString::fromUtf8(friend_names[i]);
            item.device_count = i + 1;
            item.note = QStringLiteral("最近传送 %1 天前").arg(i + 1);
            item.added_at = 1760000000;
            store.add_friend(item);
        }
        const char* group_names[] = {"项目组", "家人"};
        for (int i = 0; i < 2; ++i) {
            ShareGroup group;
            group.id = QStringLiteral("sg-%1").arg(i);
            group.name = QString::fromUtf8(group_names[i]);
            group.device_count = 2 + i;
            group.active = true;
            group.created_at = 1760000000;
            store.add_share_group(group);
        }
        const char* record_targets[] = {"我的笔记本", "zhang"};
        for (int i = 0; i < 12; ++i) {
            ShareRecord record;
            record.id = QStringLiteral("sr-%1").arg(i);
            record.content = QStringLiteral("安装包-%1.zip").arg(i);
            record.target = QString::fromUtf8(record_targets[i % 2]);
            record.method = QStringLiteral("我的设备");
            record.status = QStringLiteral("completed");
            record.size = QStringLiteral("156 MB");
            record.created_at = 1760000000 + i;
            store.add_share_record(record);
        }
        auto* account = new proto::AccountPage();
        account->resize(1120, 720);
        account->show();
        const auto pump_account = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump_account(8);
        theme.set_theme(ThemeType::Light);
        account->refresh();
        pump_account(8);
        account->grab().save(out_dir + "/account_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/account_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        account->refresh();
        pump_account(8);
        account->grab().save(out_dir + "/account_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/account_dark_1120.png"));
        delete account;
        return 0;
    }

    if (share_groups_mode) {
        // 分享组页走查(UI-RD-002 share-groups 屏):.group-card(图标盘 +
        // 活跃 tag.ok + 成员 chips + 删除钮)、两列网格、组内设备区,
        // 亮暗各一张。夹具对齐原型演示数据量级(2 组 / 3 设备)。
        LocalStore& store = LocalStore::instance();
        for (const ShareGroup& group : store.share_groups()) {
            store.remove_share_group(group.id);
        }
        for (const PairedDevice& device : store.paired_devices()) {
            store.remove_paired_device(device.id);
        }
        LocalProfile profile;
        profile.id = QStringLiteral("8f2c9a1d");
        profile.nickname = QStringLiteral("我");
        profile.phone = QStringLiteral("138****0000");
        profile.logged_in = false;
        profile.updated_at = 1760000000;
        store.save_profile(profile);
        for (int i = 0; i < 3; ++i) {
            PairedDevice device;
            device.id = QStringLiteral("dev-%1").arg(i);
            device.name = QStringLiteral("我的设备 %1").arg(i + 1);
            device.platform = QStringLiteral("linux");
            device.code = QStringLiteral("60%1 42%1").arg(i);
            device.paired_at = 1760000000;
            device.online = i == 0;
            store.add_paired_device(device);
        }
        const struct {
            const char* name;
            const char* members[4];
            int member_count;
            int devices;
        } demo_groups[] = {
            {"家庭共享", {"我", "zhang", "wang", "chen"}, 4, 6},
            {"项目组", {"我", "chen"}, 2, 4},
        };
        for (int i = 0; i < 2; ++i) {
            ShareGroup group;
            group.id = QStringLiteral("sg-%1").arg(i);
            group.name = QString::fromUtf8(demo_groups[i].name);
            for (int m = 0; m < demo_groups[i].member_count; ++m) {
                group.members << QString::fromUtf8(demo_groups[i].members[m]);
            }
            group.device_count = demo_groups[i].devices;
            group.active = true;
            group.created_at = 1760000000;
            store.add_share_group(group);
        }
        auto* groups = new proto::ShareGroupsPage();
        groups->resize(1120, 720);
        groups->show();
        const auto pump_groups = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump_groups(8);
        theme.set_theme(ThemeType::Light);
        groups->refresh();
        pump_groups(8);
        groups->grab().save(out_dir + "/share_groups_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_groups_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        groups->refresh();
        pump_groups(8);
        groups->grab().save(out_dir + "/share_groups_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_groups_dark_1120.png"));
        delete groups;
        return 0;
    }

    if (share_records_mode) {
        // 分享记录页走查(UI-RD-002 share-records 屏):节头两行 + .segmented
        // 分段选择、五列表格(内容/对象/方式/时间/状态)、notice,亮暗各一张。
        // 夹具对齐原型演示数据量级(3 条:直传/分组/一次性码)。
        LocalStore& store = LocalStore::instance();
        store.clear_share_records();
        const struct {
            const char* content;
            const char* target;
            const char* method;
            const char* status;
            const char* size;
            qint64 age_days;
        } demo_records[] = {
            {"项目资料归档.zip", "zhang", "好友直传", "completed", "156 MB", 1},
            {"Ubuntu 24.04.iso", "家庭共享", "分组同步", "completed", "2.8 GB", 3},
            {"设计稿-v2.fig", "一次性码", "一次性码", "canceled", "84 MB", 5},
        };
        for (const auto& demo : demo_records) {
            ShareRecord record;
            record.id = QStringLiteral("sr-%1").arg(demo.age_days);
            record.content = QString::fromUtf8(demo.content);
            record.target = QString::fromUtf8(demo.target);
            record.method = QString::fromUtf8(demo.method);
            record.status = QString::fromUtf8(demo.status);
            record.size = QString::fromUtf8(demo.size);
            record.created_at = 1760000000 - demo.age_days * 86400;
            store.add_share_record(record);
        }
        auto* records = new proto::ShareRecordsPage();
        records->resize(1120, 720);
        records->show();
        const auto pump_records = [&app](int rounds) {
            for (int k = 0; k < rounds; ++k) {
                app.processEvents();
                app.sendPostedEvents(nullptr, QEvent::LayoutRequest);
                app.sendPostedEvents(nullptr, QEvent::DeferredDelete);
            }
        };
        pump_records(8);
        theme.set_theme(ThemeType::Light);
        records->refresh();
        pump_records(8);
        records->grab().save(out_dir + "/share_records_light_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_records_light_1120.png"));
        theme.set_theme(ThemeType::Dark);
        records->refresh();
        pump_records(8);
        records->grab().save(out_dir + "/share_records_dark_1120.png");
        std::printf("saved %s\n", qPrintable(out_dir + "/share_records_dark_1120.png"));
        delete records;
        return 0;
    }

    const auto shoot_all = [&](const QString& suffix) {
        go(QStringLiteral("下载任务"));
        shell.download->set_display_style(TaskDisplayStyle::Table);
        snap("download_table_" + suffix);
        shell.download->set_display_style(TaskDisplayStyle::Grid);
        snap("download_grid_" + suffix);
        shell.download->set_display_style(TaskDisplayStyle::Table);
        go(QStringLiteral("已完成"));
        snap("download_completed_" + suffix);
        shell.download->toggle_display_style();
        snap("download_completed_grid_" + suffix);
        shell.download->toggle_display_style();
        go(QStringLiteral("云盘空间"));
        snap("cloud_" + suffix);
        go(QStringLiteral("资源搜索"));
        snap("discovery_" + suffix);
        go(QStringLiteral("回收站"));
        snap("trash_" + suffix);
        go(QStringLiteral("偏好设置"));
        snap("settings_" + suffix);
        // 设置组特写(做种/回收站/关于与更新组在滚动区折叠线以下,整窗截图看不到)
        for (auto* box : shell.root->findChildren<QGroupBox*>()) {
            const QString title = box->title();
            QString tag;
            if (title.contains(QString::fromUtf8("做种"))) {
                tag = "settings_seeding";
            } else if (title.contains(QString::fromUtf8("回收站"))) {
                tag = "settings_trash";
            } else if (title.contains(QString::fromUtf8("资源搜索"))) {
                tag = "settings_search";
            } else if (title.contains(QString::fromUtf8("关于 Falcon")) ||
                       title.contains(QString::fromUtf8("关于与更新"))) {
                tag = "settings_about";
            } else {
                continue;
            }
            const QString path = out_dir + "/" + tag + "_" + suffix + ".png";
            if (!box->grab().save(path)) {
                std::fprintf(stderr, "failed to save %s\n", qPrintable(path));
            } else {
                std::printf("saved %s\n", qPrintable(path));
            }
        }
        snap_add_dialog("add_dialog_" + suffix);
    };

    if (redesign_mode) {
        // 重设计提案全集:三方向 × 亮暗 × 14 功能面(1200 宽;960 挤压不在
        // 本单范围)。token 替换只发生在沙盒会话内,生产主题文件零触碰。
        shell.root->resize(1200, 800);
        for (const auto& dir : kRedesignDirections) {
            for (int t = 0; t < 2; ++t) {
                const bool dark = t == 1;
                const ThemeType theme_type = dark ? ThemeType::Dark : ThemeType::Light;
                theme.set_theme(theme_type);
                const RedesignHexMap* map = dark ? dir.dark_map : dir.light_map;
                const std::size_t n = dark ? dir.dark_n : dir.light_n;
                // checkbox 图标直接切 qrc 家族变体(色值即方向 token,见
                // apply_direction_theme 注释),不再写会话 SVG 文件
                apply_direction_theme(theme.stylesheet(theme_type), map, n,
                                      dark, dir.slug);
                qApp->setPalette(direction_palette(map, n, dark));
                const QString suffix = QString::fromLatin1(dir.slug) + "_"
                    + (dark ? QStringLiteral("dark") : QStringLiteral("light"));
                std::printf("=== redesign %s ===\n", dir.title);
                shoot_all(suffix);
                snap_tray_menu(QStringLiteral("tray_menu_") + suffix);
            }
        }
        delete shell.root;
        return 0;
    } else if (prototype_mode) {
        // Match the prototype viewport and its first-screen downloading table.
        shell.root->resize(1120, 720);
        theme.set_theme(ThemeType::Dark);
        go(QStringLiteral("下载任务"));
        snap(QStringLiteral("warm-console-dark"));
        // 变体 B:会话内 token 替换,生产主题文件零触碰
        apply_cold_dark_theme(theme.stylesheet(ThemeType::Dark));
        snap(QStringLiteral("cold-utility-dark"));
    } else {
        for (const auto& sz : size_cases) {
            shell.root->resize(sz.w, sz.h);
            theme.set_theme(ThemeType::Light);
            shoot_all(QString("light_") + sz.tag);
            theme.set_theme(ThemeType::Dark);
            shoot_all(QString("dark_") + sz.tag);
        }
    }

    delete shell.root;
    return 0;
}
