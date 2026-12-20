#pragma once

#include <QString>

namespace falcon::desktop {

/// Return a detected Thunder executable, or an empty string when unavailable.
QString find_xunlei_executable();

/// Start the installed Thunder client when one is available.
bool launch_xunlei();

} // namespace falcon::desktop
