/**
 * @file main.cpp
 * @brief Falcon Desktop 应用入口
 * @author Falcon Team
 * @date 2025-12-27
 */

#include <QApplication>
#include <QIcon>
#include <QTranslator>
#include <QLibraryInfo>
#include <QLocale>
#include <cstdio>

#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/protocols/host_api.hpp>

#include "main_window.hpp"
#include "utils/deep_link.hpp"

namespace {

QString extract_falcon_url_from_argv(const QStringList& args)
{
    for (const auto& arg : args) {
        if (arg.startsWith("falcon://", Qt::CaseInsensitive) || arg.startsWith("falcon:", Qt::CaseInsensitive)) {
            return arg;
        }
    }
    return {};
}

} // namespace

int main(int argc, char* argv[])
{
    // 启动自检：列出编译期启用的内置协议
    const auto builtin_protocols = falcon::describe_builtin_protocols();
    if (builtin_protocols.empty()) {
        std::fprintf(stderr, "Falcon: no protocol handlers compiled in\n");
    }

    QApplication app(argc, argv);

    // 在加载任何 Drives 插件之前注入宿主服务表（含协议层 HTTP 能力），
    // 第三方插件经 falcon_plugin_set_host 收到后即可调用内核协议。
    falcon::drives::PluginLoader::set_host_api(falcon::protocols::host_api());

    app.setApplicationName("Falcon");
    app.setApplicationVersion("0.1.0");
    app.setOrganizationName("FalconTeam");

    // Use the prototype F mark for the application window and taskbar.
    app.setWindowIcon(QIcon(":/icons/falcon-mark.svg"));

    // Qt base translations (widgets, dialogs, etc)
    QTranslator qt_translator;
    const QString locale = QLocale::system().name(); // e.g. zh_CN
    (void)qt_translator.load("qtbase_" + locale, QLibraryInfo::path(QLibraryInfo::TranslationsPath));
    app.installTranslator(&qt_translator);

    // App translations (optional; may not exist in dev builds)
    QTranslator app_translator;
    if (!app_translator.load(":/i18n/falcon_desktop_" + locale + ".qm")) {
        (void)app_translator.load("falcon_desktop_" + locale, QCoreApplication::applicationDirPath() + "/i18n");
    }
    app.installTranslator(&app_translator);

    falcon::desktop::MainWindow window;
    window.show();

    // Optional: handle `falcon://add?url=...` deep-link
    const QString falcon_arg = extract_falcon_url_from_argv(app.arguments());
    if (!falcon_arg.isEmpty()) {
        const QString url = falcon::desktop::falcon_deep_link_url(falcon_arg);
        if (!url.isEmpty()) {
            QMetaObject::invokeMethod(&window, [url, &window]() { window.open_url(url); }, Qt::QueuedConnection);
        }
    }

    return app.exec();
}
