#include <falcon/positioned_output.hpp>

#include <algorithm>
#include <limits>
#include <stdexcept>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace falcon {

PositionedOutput::PositionedOutput(const std::filesystem::path& path)
    : path_(path), file_(path, std::ios::binary | std::ios::in | std::ios::out) {
    if (!file_.is_open()) {
        throw std::runtime_error("Unable to open temporary output file: " + path.string());
    }
}

PositionedOutput::~PositionedOutput() = default;

void PositionedOutput::write_at(std::uint64_t offset, const void* data, std::size_t size) {
    if (size == 0) return;
    if (!data) throw std::invalid_argument("Positioned output data is null");
    if (size > std::numeric_limits<std::uint64_t>::max() - offset) {
        throw std::overflow_error("Positioned output range overflows");
    }
    const auto end = offset + static_cast<std::uint64_t>(size);
    if (end > static_cast<std::uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        throw std::out_of_range("Positioned output range exceeds stream limits");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    file_.clear();
    file_.seekp(static_cast<std::streamoff>(offset), std::ios::beg);
    if (!file_) throw std::runtime_error("Unable to seek temporary output file");
    file_.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
    if (!file_) throw std::runtime_error("Unable to write temporary output file");
    record_range(offset, end);
}

void PositionedOutput::flush_durable() {
    std::lock_guard<std::mutex> lock(mutex_);
    file_.flush();
    if (!file_) throw std::runtime_error("Unable to flush temporary output file");
#ifdef _WIN32
    HANDLE handle = CreateFileW(path_.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE) {
        throw std::runtime_error("Unable to open temporary output for durable flush");
    }
    const BOOL ok = FlushFileBuffers(handle);
    CloseHandle(handle);
    if (!ok) throw std::runtime_error("Unable to durably flush temporary output file");
#else
    const int fd = ::open(path_.c_str(), O_RDWR);
    if (fd < 0) throw std::runtime_error("Unable to open temporary output for durable flush");
    const int result = ::fsync(fd);
    ::close(fd);
    if (result != 0) throw std::runtime_error("Unable to durably flush temporary output file");
#endif
}

Bytes PositionedOutput::written_bytes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return written_bytes_;
}

void PositionedOutput::record_range(std::uint64_t begin, std::uint64_t end) {
    auto it = ranges_.lower_bound(begin);
    if (it != ranges_.begin()) {
        auto previous = std::prev(it);
        if (previous->second >= begin) it = previous;
    }

    std::uint64_t overlap = 0;
    auto merged_begin = begin;
    auto merged_end = end;
    while (it != ranges_.end() && it->first <= merged_end) {
        const auto overlap_begin = std::max(begin, it->first);
        const auto overlap_end = std::min(end, it->second);
        if (overlap_begin < overlap_end) overlap += overlap_end - overlap_begin;
        merged_begin = std::min(merged_begin, it->first);
        merged_end = std::max(merged_end, it->second);
        it = ranges_.erase(it);
    }

    written_bytes_ += (end - begin) - overlap;
    ranges_.emplace(merged_begin, merged_end);
}

} // namespace falcon
