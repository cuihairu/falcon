#pragma once

#include <falcon/types.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>

namespace falcon {

/// Replaceable byte sink for a transfer's output (DLC-106d).
///
/// Protocol handlers write through this interface so an embedding application
/// can substitute its own storage (or a deliberately failing one) without
/// touching the transfer code. Failures surface as exceptions; the session
/// reports the task as failed and never as completed.
class IDownloadOutput {
public:
    virtual ~IDownloadOutput() = default;  // GCOVR_EXCL_LINE

    /// Random-access write. Throws on any storage failure.
    virtual void write_at(std::uint64_t offset, const void* data, std::size_t size) = 0;
    /// Flush buffered bytes and request durable storage.
    virtual void flush_durable() = 0;
    /// Bytes accepted so far (used for progress accounting).
    [[nodiscard]] virtual Bytes written_bytes() const = 0;
};

/// Creates the output for a transfer at `path`.
using DownloadOutputFactory =
    std::function<std::unique_ptr<IDownloadOutput>(const std::filesystem::path& path)>;

/// Default factory: the on-disk random-access output with resume support.
[[nodiscard]] std::unique_ptr<IDownloadOutput> make_file_output(
    const std::filesystem::path& path);

} // namespace falcon
