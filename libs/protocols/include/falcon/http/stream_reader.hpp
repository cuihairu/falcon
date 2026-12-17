#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>

namespace falcon::protocols::http {

/// Incremental body reader used by continuous HTTP transfers. It does not
/// require Content-Length: each received chunk is committed to the sink in
/// order, and transport EOF is reported by finish().
class StreamReader final {
public:
    using WriteChunk = std::function<bool(const std::uint8_t*, std::size_t)>;
    using IsCancelled = std::function<bool()>;

    explicit StreamReader(WriteChunk write_chunk, IsCancelled is_cancelled = {});

    /// Consume one transport callback chunk. Returns the byte count on
    /// success; zero asks the transport to stop on cancellation or sink error.
    std::size_t consume(const void* data, std::size_t size);

    /// Mark clean EOF. A stream is successful only if no cancellation or sink
    /// failure occurred before EOF.
    bool finish();

    [[nodiscard]] std::uint64_t bytes_read() const noexcept { return bytes_read_; }
    [[nodiscard]] bool cancelled() const noexcept { return cancelled_; }
    [[nodiscard]] bool failed() const noexcept { return failed_; }
    [[nodiscard]] bool finished() const noexcept { return finished_; }

private:
    WriteChunk write_chunk_;
    IsCancelled is_cancelled_;
    std::uint64_t bytes_read_ = 0;
    bool cancelled_ = false;
    bool failed_ = false;
    bool finished_ = false;
};

}  // namespace falcon::protocols::http
