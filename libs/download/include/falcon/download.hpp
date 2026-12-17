#pragma once

#include <falcon/download_engine.hpp>

#include <memory>

namespace falcon {

/// Create a DownloadEngine with the built-in handlers enabled by this build.
/// Applications can register or replace additional handlers after creation.
[[nodiscard]] std::unique_ptr<DownloadEngine> create_download_engine();

} // namespace falcon
