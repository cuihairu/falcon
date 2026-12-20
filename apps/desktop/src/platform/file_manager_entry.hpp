#pragma once

#include <QString>

namespace falcon::desktop::platform {

/// Whether the current desktop platform supports a file-manager launcher entry.
bool file_manager_entry_supported();

/// Whether Falcon's launcher entry is currently registered for the current user.
bool file_manager_entry_enabled();

/// Register or remove the current user's file-manager launcher entry.
bool set_file_manager_entry_enabled(bool enabled, const QString& executable_path = {});

} // namespace falcon::desktop::platform
