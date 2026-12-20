#include "platform/file_manager_entry.hpp"

namespace falcon::desktop::platform {

bool file_manager_entry_supported() { return false; }
bool file_manager_entry_enabled() { return false; }
bool set_file_manager_entry_enabled(bool, const QString&) { return false; }

} // namespace falcon::desktop::platform
