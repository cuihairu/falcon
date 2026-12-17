#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

namespace falcon::protocols::http {

/// Half-open byte interval [begin, end). The HTTP Range header uses an
/// inclusive last byte, so conversion happens only at this boundary.
struct ByteRange {
    std::uint64_t begin = 0;
    std::uint64_t end = 0;

    [[nodiscard]] bool valid(std::uint64_t total_size) const noexcept;
    /// Value for CURLOPT_RANGE (without the `bytes=` unit prefix).
    [[nodiscard]] std::string curl_spec() const;
    [[nodiscard]] std::uint64_t size() const noexcept {
        return end > begin ? end - begin : 0;
    }
};

enum class RangeReadFailure {
    None,
    InvalidRange,
    MissingResponse,
    StatusNotPartial,
    MissingContentRange,
    MalformedContentRange,
    RangeMismatch,
    TotalMismatch,
    BodyLengthMismatch,
    SinkFailure,
};

/// HTTP 206 gate and body writer for one exact range request. Response bodies
/// are withheld from the sink until status and Content-Range match the request.
class RangeReader final {
public:
    using WriteChunk = std::function<bool(const std::uint8_t*, std::size_t)>;

    RangeReader(ByteRange requested, std::uint64_t total_size,
                WriteChunk write_chunk);

    /// Feed raw libcurl header callback data, including status lines and the
    /// blank line that terminates each response header block.
    std::size_t consume_header(const char* data, std::size_t size);
    /// Feed body bytes. Redirect/interim and rejected response bodies are
    /// consumed by transport but never passed to the sink.
    std::size_t consume(const void* data, std::size_t size);
    /// Complete only after a valid 206 delivered precisely the requested bytes.
    bool finish();

    [[nodiscard]] std::uint64_t bytes_read() const noexcept { return bytes_read_; }
    [[nodiscard]] long response_status() const noexcept { return response_status_; }
    [[nodiscard]] RangeReadFailure failure() const noexcept { return failure_; }

private:
    void begin_response(long status);
    void finish_headers();
    void reject(RangeReadFailure failure) noexcept;

    ByteRange requested_;
    std::uint64_t total_size_;
    WriteChunk write_chunk_;
    std::uint64_t bytes_read_ = 0;
    long response_status_ = 0;
    long header_status_ = 0;
    std::string content_range_;
    RangeReadFailure failure_ = RangeReadFailure::None;
    bool headers_complete_ = false;
    bool body_accepted_ = false;
    bool suppress_body_ = false;
    bool finished_ = false;
};

}  // namespace falcon::protocols::http
