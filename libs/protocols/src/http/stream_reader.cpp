#include <falcon/http/stream_reader.hpp>

#include <limits>
#include <utility>

namespace falcon::protocols::http {

StreamReader::StreamReader(WriteChunk write_chunk, IsCancelled is_cancelled)
    : write_chunk_(std::move(write_chunk)), is_cancelled_(std::move(is_cancelled)) {}

std::size_t StreamReader::consume(const void* data, std::size_t size) {
    if (finished_ || failed_ || cancelled_) return 0;
    try {
        if (is_cancelled_ && is_cancelled_()) {
            cancelled_ = true;
            return 0;
        }
    } catch (...) {
        failed_ = true;
        return 0;
    }
    if (size == 0) return 0;
    if (!data || !write_chunk_ ||
        size > std::numeric_limits<std::uint64_t>::max() - bytes_read_) {
        failed_ = true;
        return 0;
    }
    bool written = false;
    try {
        written = write_chunk_(static_cast<const std::uint8_t*>(data), size);
    } catch (...) {
        failed_ = true;
        return 0;
    }
    if (!written) {
        failed_ = true;
        return 0;
    }
    bytes_read_ += size;
    return size;
}

bool StreamReader::finish() {
    if (finished_) return false;
    finished_ = true;
    if (!failed_ && !cancelled_ && is_cancelled_) {
        try {
            cancelled_ = is_cancelled_();
        } catch (...) {
            failed_ = true;
        }
    }
    return !failed_ && !cancelled_;
}

}  // namespace falcon::protocols::http
