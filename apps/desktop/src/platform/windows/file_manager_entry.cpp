#include "platform/file_manager_entry.hpp"

#ifdef Q_OS_WIN

#include <QCoreApplication>
#include <QDir>

#include <windows.h>
#include <shlobj.h>

namespace falcon::desktop::platform {
namespace {

constexpr wchar_t kClsidPath[] =
    L"Software\\Classes\\CLSID\\{A9B4A6B0-8F84-4B55-9D16-5B8E3B4F6C21}";
constexpr wchar_t kNamespacePath[] =
    L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\MyComputer\\NameSpace\\{A9B4A6B0-8F84-4B55-9D16-5B8E3B4F6C21}";

bool set_string(HKEY key, const wchar_t* name, const std::wstring& value)
{
    return RegSetValueExW(key, name, 0, REG_SZ,
                          reinterpret_cast<const BYTE*>(value.c_str()),
                          static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
}

bool set_dword(HKEY key, const wchar_t* name, DWORD value)
{
    return RegSetValueExW(key, name, 0, REG_DWORD,
                          reinterpret_cast<const BYTE*>(&value), sizeof(value)) == ERROR_SUCCESS;
}

bool create_key(HKEY root, const wchar_t* path, HKEY* key)
{
    return RegCreateKeyExW(root, path, 0, nullptr, REG_OPTION_NON_VOLATILE,
                           KEY_SET_VALUE | KEY_CREATE_SUB_KEY | KEY_QUERY_VALUE,
                           nullptr, key, nullptr) == ERROR_SUCCESS;
}

std::wstring executable_command(const QString& executable_path)
{
    const QString path = executable_path.isEmpty()
        ? QCoreApplication::applicationFilePath()
        : executable_path;
    return QStringLiteral("\"%1\"").arg(QDir::toNativeSeparators(path)).toStdWString();
}

/// 「此电脑」入口的打开目标：带 --page 参数直达内置资源管理器「我的资源」
/// （原型决策：从此入口进来的意图是看文件，不是看任务——不开主界面默认页）
std::wstring open_command(const QString& executable_path)
{
    return executable_command(executable_path) + L" --page my-library";
}

} // namespace

bool file_manager_entry_supported() { return true; }

bool file_manager_entry_enabled()
{
    HKEY key = nullptr;
    const bool exists = RegOpenKeyExW(HKEY_CURRENT_USER, kNamespacePath, 0,
                                      KEY_QUERY_VALUE, &key) == ERROR_SUCCESS;
    if (key) RegCloseKey(key);
    return exists;
}

bool set_file_manager_entry_enabled(bool enabled, const QString& executable_path)
{
    if (!enabled) {
        const LONG namespace_result = RegDeleteTreeW(HKEY_CURRENT_USER, kNamespacePath);
        const LONG clsid_result = RegDeleteTreeW(HKEY_CURRENT_USER, kClsidPath);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return (namespace_result == ERROR_SUCCESS || namespace_result == ERROR_FILE_NOT_FOUND) &&
               (clsid_result == ERROR_SUCCESS || clsid_result == ERROR_FILE_NOT_FOUND);
    }

    HKEY clsid = nullptr;
    if (!create_key(HKEY_CURRENT_USER, kClsidPath, &clsid)) return false;
    bool ok = set_string(clsid, nullptr, L"Falcon") &&
              set_string(clsid, L"LocalizedString", L"Falcon") &&
              set_dword(clsid, L"System.IsPinnedToNameSpaceTree", 1);

    HKEY icon = nullptr;
    if (ok && create_key(clsid, L"DefaultIcon", &icon)) {
        ok = set_string(icon, nullptr, executable_command(executable_path));
        RegCloseKey(icon);
    } else {
        ok = false;
    }

    HKEY shell = nullptr;
    if (ok && create_key(clsid, L"shell\\open\\command", &shell)) {
        ok = set_string(shell, nullptr, open_command(executable_path));
        RegCloseKey(shell);
    } else {
        ok = false;
    }
    RegCloseKey(clsid);

    HKEY namespace_key = nullptr;
    if (ok && create_key(HKEY_CURRENT_USER, kNamespacePath, &namespace_key)) {
        ok = set_string(namespace_key, nullptr, L"Falcon");
        RegCloseKey(namespace_key);
    } else {
        ok = false;
    }
    if (!ok) {
        RegDeleteTreeW(HKEY_CURRENT_USER, kNamespacePath);
        RegDeleteTreeW(HKEY_CURRENT_USER, kClsidPath);
        return false;
    }
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return true;
}

} // namespace falcon::desktop::platform

#else
#error "The Windows file-manager entry source must only be compiled on Windows"
#endif
