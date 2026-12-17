#include <falcon/http/range_reader.hpp>

#include <algorithm>
#include <charconv>
#include <cctype>
#include <limits>
#include <string_view>
#include <utility>

namespace falcon::protocols::http {
namespace {

std::string_view trim(std::string_view value) {
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.front()))) {
        value.remove_prefix(1);
    }
    while (!value.empty() && std::isspace(static_cast<unsigned char>(value.back()))) {
        value.remove_suffix(1);
    }
    return value;
}

bool parse_uint(std::string_view text, std::uint64_t& value) {
    if (text.empty()) return false;
    const auto result = std::from_chars(text.data(), text.data() + text.size(), value);
    return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}

struct ContentRange {
    std::uint64_t begin = 0;
    std::uint64_t inclusive_end = 0;
    std::uint64_t total = 0;
};

bool parse_content_range(std::string_view value, ContentRange& out) {
    value = trim(value);
    if (value.size() < 7) return false;
    std::string unit(value.substr(0, 5));
    std::transform(unit.begin(), unit.end(), unit.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (unit != "bytes" || !std::isspace(static_cast<unsigned char>(value[5]))) {
        return false;
    }
    value = trim(value.substr(6));
    const auto dash = value.find('-');
    const auto slash = value.find('/');
    if (dash == std::string_view::npos || slash == std::string_view::npos ||
        slash <= dash || value.find('/', slash + 1) != std::string_view::npos) {
        return false;
    }
    return parse_uint(trim(value.substr(0, dash)), out.begin) &&
           parse_uint(trim(value.substr(dash + 1, slash - dash - 1)),
                      out.inclusive_end) &&
           parse_uint(trim(value.substr(slash + 1)), out.total);
}

}  // namespace

bool ByteRange::valid(std::uint64_t total_size) const noexcept {
    return end > begin && end <= total_size;
}

std::string ByteRange::curl_spec() const {
    if (end <= begin) return {};
    return std::to_string(begin) + "-" + std::to_string(end - 1);
}

RangeReader::RangeReader(ByteRange requested, std::uint64_t total_size,
                         WriteChunk write_chunk)
    : requested_(requested), total_size_(total_size),
      write_chunk_(std::move(write_chunk)) {
    if (!requested_.valid(total_size_)) reject(RangeReadFailure::InvalidRange);
}

void RangeReader::reject(RangeReadFailure failure) noexcept {
    if (failure_ == RangeReadFailure::None) failure_ = failure;
    body_accepted_ = false;
}

void RangeReader::begin_response(long status) {
    header_status_ = status;
    response_status_ = status;
    content_range_.clear();
    headers_complete_ = false;
    body_accepted_ = false;
    suppress_body_ = (status >= 100 && status < 200) ||
                     (status >= 300 && status < 400);
    // A redirect or interim response body is not part of the requested range.
    // The following status line starts the final response block.
    failure_ = requested_.valid(total_size_)
        ? RangeReadFailure::None : RangeReadFailure::InvalidRange;
}

void RangeReader::finish_headers() {
    headers_complete_ = true;
    if (suppress_body_) return;
    if (header_status_ != 206) {
        reject(RangeReadFailure::StatusNotPartial);
        return;
    }
    if (content_range_.empty()) {
        reject(RangeReadFailure::MissingContentRange);
        return;
    }
    ContentRange parsed;
    if (!parse_content_range(content_range_, parsed)) {
        reject(RangeReadFailure::MalformedContentRange);
        return;
    }
    if (parsed.begin != requested_.begin ||
        parsed.inclusive_end != requested_.end - 1) {
        reject(RangeReadFailure::RangeMismatch);
        return;
    }
    if (parsed.total != total_size_ || parsed.total <= parsed.inclusive_end) {
        reject(RangeReadFailure::TotalMismatch);
        return;
    }
    body_accepted_ = true;
}

std::size_t RangeReader::consume_header(const char* data, std::size_t size) {
    if (!data || finished_) return 0;
    const std::string_view line(data, size);
    if (line.rfind("HTTP/", 0) == 0) {
        const auto space = line.find(' ');
        long status = 0;
        if (space != std::string_view::npos) {
            const auto digits = trim(line.substr(space + 1));
            const auto end = digits.find(' ');
            const auto status_text = digits.substr(0, end);
            const auto result = std::from_chars(status_text.data(),
                                                status_text.data() + status_text.size(),
                                                status);
            if (result.ec != std::errc{} || result.ptr != status_text.data() + status_text.size()) {
                status = 0;
            }
        }
        begin_response(status);
        return size;
    }

    if (line == "\r\n" || line == "\n") {
        finish_headers();
        return size;
    }

    const auto colon = line.find(':');
    if (colon != std::string_view::npos) {
        std::string name(line.substr(0, colon));
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        if (name == "content-range") {
            content_range_ = std::string(trim(line.substr(colon + 1)));
        }
    }
    return size;
}

std::size_t RangeReader::consume(const void* data, std::size_t size) {
    if (finished_) return 0;
    if (suppress_body_) return size;
    if (!body_accepted_ || failure_ != RangeReadFailure::None) return size;
    const auto expected = requested_.size();
    if (size > expected - bytes_read_) {
        reject(RangeReadFailure::BodyLengthMismatch);
        return size;
    }
    if (size == 0) return 0;
    if (!data || !write_chunk_) {
        reject(RangeReadFailure::SinkFailure);
        return 0;
    }
    bool written = false;
    try {
        written = write_chunk_(static_cast<const std::uint8_t*>(data), size);
    } catch (...) {
        written = false;
    }
    if (!written) {
        reject(RangeReadFailure::SinkFailure);
        return 0;
    }
    bytes_read_ += size;
    return size;
}

bool RangeReader::finish() {
    if (finished_) return false;
    finished_ = true;
    if (failure_ != RangeReadFailure::None || !headers_complete_ ||
        !body_accepted_) return false;
    if (bytes_read_ != requested_.size()) {
        reject(RangeReadFailure::BodyLengthMismatch);
        return false;
    }
    return true;
}

}  // namespace falcon::protocols::http
