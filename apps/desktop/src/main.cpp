/**
 * @file main.cpp
 * @brief Falcon Desktop 应用入口
 * @author Falcon Team
 * @date 2025-12-27
 */

#include <QApplication>
#include <QIcon>
#include <QFont>
#include <QFontDatabase>
#include <QTranslator>
#include <QLibraryInfo>
#include <QStandardPaths>
#include <QLocale>
#include <cstdio>

#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/protocols/host_api.hpp>

#include "main_window.hpp"
#include "utils/deep_link.hpp"
#include "utils/single_instance.hpp"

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

    const int noto_font_id = QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/NotoSansSC-VF.ttf"));
    if (noto_font_id >= 0) {
        const QStringList families = QFontDatabase::applicationFontFamilies(noto_font_id);
        if (!families.isEmpty()) {
            QFont ui_font(families.constFirst());
            ui_font.setStyleHint(QFont::SansSerif, QFont::PreferAntialias);
            ui_font.setStyleStrategy(static_cast<QFont::StyleStrategy>(
                QFont::PreferAntialias | QFont::NoSubpixelAntialias));
            ui_font.setHintingPreference(QFont::PreferVerticalHinting);
            app.setFont(ui_font);
        }
    }
    (void)QFontDatabase::addApplicationFont(
        QStringLiteral(":/fonts/JetBrainsMono-VF.ttf"));

    // 在加载任何 Drives 插件之前注入宿主服务表（含协议层 HTTP 能力），
    // 第三方插件经 falcon_plugin_set_host 收到后即可调用内核协议。
    falcon::drives::PluginLoader::set_host_api(falcon::protocols::host_api());

    app.setApplicationName("Falcon");
    app.setApplicationVersion("0.1.0");
    app.setOrganizationName("FalconTeam");

    const QString falcon_arg = extract_falcon_url_from_argv(app.arguments());
    const QString deep_link_url = falcon_arg.isEmpty()
        ? QString()
        : falcon::desktop::falcon_deep_link_url(falcon_arg);
    falcon::desktop::SingleInstance single_instance(
        QStringLiteral("falcon-desktop"),
        QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation));
    if (!single_instance.error_string().isEmpty()) {
        const QByteArray error = single_instance.error_string().toLocal8Bit();
        std::fprintf(stderr, "Falcon: could not start single-instance service: %s\n",
                     error.constData());
        return 1;
    }
    if (!single_instance.is_primary()) {
        if (single_instance.forward_to_primary(deep_link_url)) {
            return 0;
        }
        std::fprintf(stderr,
                     "Falcon: another instance is running but could not be reached\n");
        return 1;
    }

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
    QObject::connect(&single_instance, &falcon::desktop::SingleInstance::message_received,
                     &window, [&window](const QString& url) {
        if (window.isMinimized() || !window.isVisible()) {
            window.showNormal();
        }
        window.raise();
        window.activateWindow();
        if (!url.isEmpty()) {
            window.open_url(url);
        }
    });
    window.show();

    // Optional: handle `falcon://add?url=...` deep-link
    if (!deep_link_url.isEmpty()) {
        QMetaObject::invokeMethod(&window, [deep_link_url, &window]() {
            window.open_url(deep_link_url);
        }, Qt::QueuedConnection);
    }

    return app.exec();
}
