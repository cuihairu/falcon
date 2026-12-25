#pragma once

#include <falcon/download_engine.hpp>
#include <falcon/download_output.hpp>

#include <memory>

namespace falcon {

/// Create a DownloadEngine with the built-in handlers enabled by this build.
/// Applications can register or replace additional handlers after creation.
[[nodiscard]] std::unique_ptr<DownloadEngine> create_download_engine();

/// Create a DownloadEngine with caller-supplied concurrency/budget EngineConfig
/// and all built-in handlers enabled by this build.
[[nodiscard]] std::unique_ptr<DownloadEngine> create_download_engine(
    const EngineConfig& config);

} // namespace falcon
