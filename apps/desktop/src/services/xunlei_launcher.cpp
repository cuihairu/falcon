#include "xunlei_launcher.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>

namespace falcon::desktop {
namespace {

QString executable_from_uninstall(const QString& root)
{
#ifdef Q_OS_WIN
    QSettings uninstall(root, QSettings::NativeFormat);
    for (const auto& group : uninstall.childGroups()) {
        uninstall.beginGroup(group);
        const auto display_name = uninstall.value(QStringLiteral("DisplayName")).toString();
        const auto icon = uninstall.value(QStringLiteral("DisplayIcon")).toString();
        const auto install = uninstall.value(QStringLiteral("InstallLocation")).toString();
        uninstall.endGroup();
        if (!display_name.contains(QStringLiteral("迅雷"), Qt::CaseInsensitive) &&
            !display_name.contains(QStringLiteral("Thunder"), Qt::CaseInsensitive)) continue;
        const auto icon_path = icon.section(',', 0, 0).trimmed().remove('"');
        if (QFileInfo(icon_path).isExecutable()) return QFileInfo(icon_path).absoluteFilePath();
        const auto candidate = QDir(install).filePath(QStringLiteral("Program/Thunder.exe"));
        if (QFileInfo(candidate).isExecutable()) return QFileInfo(candidate).absoluteFilePath();
    }
#else
    Q_UNUSED(root);
#endif
    return {};
}

} // namespace

QString find_xunlei_executable()
{
#ifdef Q_OS_WIN
    const QStringList names{QStringLiteral("Thunder.exe"), QStringLiteral("Thunder"),
                            QStringLiteral("xunlei.exe"), QStringLiteral("xunlei")};
    for (const auto& name : names) {
        const auto path = QStandardPaths::findExecutable(name);
        if (!path.isEmpty()) return path;
    }
    const QStringList known{
        QStringLiteral("C:/Program Files/Thunder Network/Thunder/Program/Thunder.exe"),
        QStringLiteral("C:/Program Files (x86)/Thunder Network/Thunder/Program/Thunder.exe"),
        QStringLiteral("C:/Program Files/Xunlei/Thunder/Program/Thunder.exe"),
        QStringLiteral("C:/Program Files (x86)/Xunlei/Thunder/Program/Thunder.exe")};
    for (const auto& path : known)
        if (QFileInfo(path).isExecutable()) return QFileInfo(path).absoluteFilePath();
    const QStringList uninstall_roots{
        QStringLiteral("HKEY_CURRENT_USER/Software/Microsoft/Windows/CurrentVersion/Uninstall"),
        QStringLiteral("HKEY_LOCAL_MACHINE/Software/Microsoft/Windows/CurrentVersion/Uninstall"),
        QStringLiteral("HKEY_LOCAL_MACHINE/Software/WOW6432Node/Microsoft/Windows/CurrentVersion/Uninstall")};
    for (const auto& root : uninstall_roots) {
        const auto path = executable_from_uninstall(root);
        if (!path.isEmpty()) return path;
    }
#endif
    return {};
}

bool launch_xunlei()
{
    const auto executable = find_xunlei_executable();
    return !executable.isEmpty() && QProcess::startDetached(executable, {});
}

} // namespace falcon::desktop
