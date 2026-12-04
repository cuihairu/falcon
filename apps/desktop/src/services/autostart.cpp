/**
 * @file autostart.cpp
 * @brief 开机自启动开关实现（todo UI-TRAY-002）
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "services/autostart.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTextStream>

#if defined(Q_OS_WIN)
#include "services/autostart_win.hpp"
#endif

namespace falcon::desktop::autostart {

namespace {

/// 当前进程可执行文件绝对路径（program 为空时的缺省值）
QString resolve_program(const ProgramPath& program)
{
    return program.isEmpty() ? QCoreApplication::applicationFilePath() : program;
}

#if defined(Q_OS_UNIX) && !defined(Q_OS_MAC)
/// $XDG_CONFIG_HOME（缺省 ~/.config）——XDG autostart 根目录的父级
QString xdg_config_home()
{
    const QString from_env = qEnvironmentVariable("XDG_CONFIG_HOME");
    if (!from_env.isEmpty()) {
        return from_env;
    }
    return QDir::homePath() + QStringLiteral("/.config");
}

/// Linux XDG autostart 入口文件路径
QString linux_desktop_entry_path()
{
    return xdg_config_home() + QStringLiteral("/autostart/falcon-desktop.desktop");
}

/// [Desktop Entry] 全文（Exec 里的路径带引号，防空格断裂）
QString linux_desktop_entry_content(const QString& program)
{
    return QStringLiteral(
               "[Desktop Entry]\n"
               "Type=Application\n"
               "Name=Falcon\n"
               "Comment=Falcon Download Manager\n"
               "Exec=%1\n"
               "X-GNOME-Autostart-enabled=true\n")
        .arg(quoted_command(program));
}
#endif

#if defined(Q_OS_MAC)
/// macOS LaunchAgent 路径（~/Library/LaunchAgents/<label>.plist）
QString macos_plist_path()
{
    return QDir::homePath()
        + QStringLiteral("/Library/LaunchAgents/io.github.cuihairu.falcon.plist");
}

/// LaunchAgent plist 全文（RunAtLoad=true = 登录即拉起）
QString macos_plist_content(const QString& program)
{
    return QStringLiteral(
               "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
               "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
               "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">\n"
               "<plist version=\"1.0\">\n"
               "<dict>\n"
               "  <key>Label</key><string>io.github.cuihairu.falcon</string>\n"
               "  <key>ProgramArguments</key>\n"
               "  <array>\n"
               "    <string>%1</string>\n"
               "  </array>\n"
               "  <key>RunAtLoad</key><true/>\n"
               "</dict>\n"
               "</plist>\n")
        .arg(program.toHtmlEscaped());
}
#endif

}  // namespace

QString quoted_command(const ProgramPath& program)
{
    return QStringLiteral("\"%1\"").arg(resolve_program(program));
}

bool enabled()
{
#if defined(Q_OS_WIN)
    return !registered_command().isEmpty();
#elif defined(Q_OS_MAC)
    return QFile::exists(macos_plist_path());
#else
    return QFile::exists(linux_desktop_entry_path());
#endif
}

QString registered_command()
{
#if defined(Q_OS_WIN)
    return QString::fromStdString(query_run_command());
#else
    // 非 Windows：注册本体是入口文件存在性，命令不单独可查——
    // 读回文件里的 Exec 行（测试断言引号往返用）
    const QString path =
#if defined(Q_OS_MAC)
        macos_plist_path();
#else
        linux_desktop_entry_path();
#endif
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QString();
    }
    const QString content = QString::fromUtf8(file.readAll());
    file.close();
    const qsizetype exec_at = content.indexOf(QStringLiteral("Exec="));
    if (exec_at < 0) {
        return QString();
    }
    const qsizetype line_end = content.indexOf(QLatin1Char('\n'), exec_at);
    return content.mid(exec_at + 5, line_end - exec_at - 5).trimmed();
#endif
}

bool set_enabled(bool on, const ProgramPath& program, QString* error)
{
#if defined(Q_OS_WIN)
    std::string failure;
    const bool ok = set_run_command(on ? quoted_command(program).toStdString()
                                       : std::string(),
                                    &failure);
    if (!ok && error) {
        *error = QString::fromStdString(failure);
    }
    return ok;
#else
    const QString path =
#if defined(Q_OS_MAC)
        macos_plist_path();
#else
        linux_desktop_entry_path();
#endif
    if (!on) {
        if (!QFile::exists(path)) {
            return true;  // 未注册，幂等成功
        }
        if (!QFile::remove(path)) {
            if (error) {
                *error = QObject::tr("无法移除自启动入口：%1").arg(path);
            }
            return false;
        }
        return true;
    }

    const QString content =
#if defined(Q_OS_MAC)
        macos_plist_content(resolve_program(program));
#else
        linux_desktop_entry_content(resolve_program(program));
#endif
    QDir dir(QFileInfo(path).path());
    if (!dir.exists() && !dir.mkpath(QStringLiteral("."))) {
        if (error) {
            *error = QObject::tr("无法创建自启动目录：%1").arg(dir.path());
        }
        return false;
    }
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
        if (error) {
            *error = QObject::tr("无法写入自启动入口：%1").arg(path);
        }
        return false;
    }
    file.write(content.toUtf8());
    file.close();
    return true;
#endif
}

}  // namespace falcon::desktop::autostart
