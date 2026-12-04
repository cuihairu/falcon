/**
 * @file autostart_win.hpp
 * @brief Windows launch-on-login registration (HKCU Run key), WinAPI only.
 *
 * Kept Qt-free on purpose: the same source is compiled and executed by a
 * standalone harness on a real Windows host (todo UI-TRAY-002 Windows leg),
 * where no Qt build tree exists. Include only from .cpp files — it pulls in
 * <windows.h> (LEAN_AND_MEAN + NOMINMAX, before any Qt header).
 *
 * Command format: the quoted absolute path of the desktop executable, e.g.
 *   "C:\Program Files\Falcon\falcon-desktop.exe"
 * Quoting is mandatory (Program Files contains spaces); the caller builds it.
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#pragma once

#ifndef _WIN32
#error "autostart_win.hpp is Windows-only"
#endif

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <string>

namespace falcon::desktop::autostart {

/// Per-user launch-on-login registry key and this app's value name.
inline constexpr const wchar_t* kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
inline constexpr const wchar_t* kValueName = L"Falcon";

/// UTF-8 -> UTF-16 (registry API is wide-char only).
inline std::wstring utf8_to_wide(const std::string& utf8)
{
    if (utf8.empty()) {
        return {};
    }
    const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(),
                                         static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring wide(static_cast<size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.c_str(), static_cast<int>(utf8.size()),
                        wide.data(), size);
    return wide;
}

/**
 * @brief Read the registered launch command.
 * @return The command string, or "" when the value is absent / unreadable.
 *         (Absent = not registered; unreadable surfaces as absent here, the
 *         caller treats the toggle as off either way.)
 */
inline std::string query_run_command()
{
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return {};
    }
    DWORD type = 0;
    DWORD bytes = 0;
    std::string result;
    const LSTATUS rc = RegQueryValueExW(key, kValueName, nullptr, &type, nullptr, &bytes);
    if (rc == ERROR_SUCCESS && type == REG_SZ && bytes > 0) {
        // bytes counts the wide buffer including the L'\0' terminator
        std::wstring value(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
        DWORD read = bytes;
        if (RegQueryValueExW(key, kValueName, nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(value.data()), &read) == ERROR_SUCCESS) {
            while (!value.empty() && value.back() == L'\0') {
                value.pop_back();
            }
            const int utf8_size = WideCharToMultiByte(CP_UTF8, 0, value.c_str(),
                                                      static_cast<int>(value.size()),
                                                      nullptr, 0, nullptr, nullptr);
            result.resize(static_cast<size_t>(utf8_size));
            WideCharToMultiByte(CP_UTF8, 0, value.c_str(), static_cast<int>(value.size()),
                                result.data(), utf8_size, nullptr, nullptr);
        }
    }
    RegCloseKey(key);
    return result;
}

/**
 * @brief Write or remove the launch-on-login entry.
 * @param command_utf8 Quoted command line; empty string removes the entry.
 * @param error Optional receiver for a failure reason (UTF-8).
 * @return true on success (or when the entry was already absent on remove).
 */
inline bool set_run_command(const std::string& command_utf8, std::string* error = nullptr)
{
    HKEY key = nullptr;
    const LSTATUS opened = RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key);
    if (opened != ERROR_SUCCESS) {
        // The Run key always exists on real systems; a missing key only makes
        // removal a no-op success.
        if (command_utf8.empty()
            && (opened == ERROR_FILE_NOT_FOUND || opened == ERROR_PATH_NOT_FOUND)) {
            return true;
        }
        if (error) {
            *error = "RegOpenKeyExW(HKCU Run) failed: " + std::to_string(opened);
        }
        return false;
    }

    LSTATUS rc = ERROR_SUCCESS;
    if (command_utf8.empty()) {
        rc = RegDeleteValueW(key, kValueName);
        if (rc == ERROR_FILE_NOT_FOUND) {
            rc = ERROR_SUCCESS;  // already unregistered
        }
    } else {
        const std::wstring wide = utf8_to_wide(command_utf8);
        rc = RegSetValueExW(key, kValueName, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(wide.c_str()),
                            static_cast<DWORD>((wide.size() + 1) * sizeof(wchar_t)));
    }
    RegCloseKey(key);
    if (rc != ERROR_SUCCESS) {
        if (error) {
            *error = command_utf8.empty() ? "RegDeleteValueW failed: " : "RegSetValueExW failed: ";
            *error += std::to_string(rc);
        }
        return false;
    }
    return true;
}

}  // namespace falcon::desktop::autostart
