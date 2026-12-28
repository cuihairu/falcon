#include "platform/file_manager_entry.hpp"

#ifdef Q_OS_WIN

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QScopeGuard>
#include <QSettings>

#include <windows.h>
#include <shlobj.h>

namespace falcon::desktop::platform {
namespace {

const QString kRoot = QStringLiteral("HKEY_CURRENT_USER/");
const QString kClasses = QStringLiteral("Software/Classes/CLSID/");
const QString kComputer = QStringLiteral(
    "Software/Microsoft/Windows/CurrentVersion/Explorer/MyComputer/NameSpace/");
const QString kId = QStringLiteral("{B28257CA-BFD3-4439-8178-2BF12994AD01}");
const QString kLegacyId = QStringLiteral("{A9B4A6B0-8F84-4B55-9D16-5B8E3B4F6C21}");
constexpr int kDriveDescription = 6;

QString command(const QString& executable)
{
    return QStringLiteral("\"%1\" --page my-library").arg(QDir::toNativeSeparators(executable));
}

bool remove_registration(const QString& id)
{
    for (const auto& prefix : {kComputer, kClasses}) {
        const auto key = QDir::toNativeSeparators(prefix + id).toStdWString();
        const auto result = RegDeleteTreeW(HKEY_CURRENT_USER, key.c_str());
        if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND &&
            result != ERROR_PATH_NOT_FOUND) return false;
    }
    return true;
}

// Only remove shortcuts made by the previous Falcon build.
bool remove_legacy_shortcut()
{
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_NetHood, KF_FLAG_DONT_VERIFY, nullptr, &folder)))
        return false;
    const QString path = QDir(QString::fromWCharArray(folder)).filePath(QStringLiteral("Falcon.lnk"));
    CoTaskMemFree(folder);
    if (!QFileInfo::exists(path)) return true;

    IShellLinkW* link = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&link)))) return false;
    const auto release_link = qScopeGuard([link] { link->Release(); });
    IPersistFile* file = nullptr;
    if (FAILED(link->QueryInterface(IID_PPV_ARGS(&file)))) return false;
    const auto release_file = qScopeGuard([file] { file->Release(); });
    const auto native = QDir::toNativeSeparators(path).toStdWString();
    wchar_t description[256]{}, arguments[256]{};
    if (FAILED(file->Load(native.c_str(), STGM_READ)) ||
        FAILED(link->GetDescription(description, 256)) ||
        wcscmp(description, L"Falcon - My Library") != 0 ||
        FAILED(link->GetArguments(arguments, 256)) ||
        wcscmp(arguments, L"--page my-library") != 0) return true;
    if (!QFile::remove(path)) return false;
    SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, native.c_str(), nullptr);
    return true;
}

bool register_entry(const QString& executable)
{
    if (!QFileInfo(executable).isFile()) return false;
    QSettings cls(QDir::toNativeSeparators(kRoot + kClasses + kId), QSettings::NativeFormat);
    cls.setValue("Default", "Falcon");
    cls.setValue("DescriptionID", kDriveDescription);
    cls.setValue("ShellFolder/Attributes", 0);
    cls.setValue("DefaultIcon/Default", QStringLiteral("\"%1\",0").arg(QDir::toNativeSeparators(executable)));
    cls.setValue("shell/open/command/Default", command(executable));
    cls.sync();
    if (cls.status() != QSettings::NoError) return false;

    // Publish only after the class and its default action are ready.
    QSettings entry(QDir::toNativeSeparators(kRoot + kComputer + kId), QSettings::NativeFormat);
    entry.setValue("Default", "Falcon");
    entry.sync();
    return entry.status() == QSettings::NoError;
}

} // namespace

bool file_manager_entry_supported() { return true; }

bool file_manager_entry_enabled()
{
    QSettings cls(QDir::toNativeSeparators(kRoot + kClasses + kId), QSettings::NativeFormat);
    QSettings entry(QDir::toNativeSeparators(kRoot + kComputer + kId), QSettings::NativeFormat);
    return entry.value("Default").toString() == QStringLiteral("Falcon") &&
           cls.value("DescriptionID").toInt() == kDriveDescription &&
           cls.contains("ShellFolder/Attributes") &&
           cls.value("shell/open/command/Default").toString() ==
               command(QCoreApplication::applicationFilePath());
}

bool set_file_manager_entry_enabled(bool enabled, const QString& executable_path)
{
    const HRESULT init = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE) return false;
    const auto uninit = qScopeGuard([init] { if (SUCCEEDED(init)) CoUninitialize(); });

    if (enabled) {
        if (!register_entry(executable_path.isEmpty() ? QCoreApplication::applicationFilePath()
                                                       : executable_path)) return false;
    } else if (!remove_registration(kId)) {
        return false;
    }
    const bool cleaned = remove_registration(kLegacyId) && remove_legacy_shortcut();
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    PIDLIST_ABSOLUTE computer = nullptr;
    if (SUCCEEDED(SHGetSpecialFolderLocation(nullptr, CSIDL_DRIVES, &computer))) {
        SHChangeNotify(SHCNE_UPDATEDIR, SHCNF_IDLIST, computer, nullptr);
        CoTaskMemFree(computer);
    }
    return cleaned;
}

} // namespace falcon::desktop::platform

#else
#error "The Windows file-manager entry source must only be compiled on Windows"
#endif
