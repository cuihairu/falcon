#pragma once

#include <falcon/types.hpp>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <vector>

namespace falcon {

/// Thread-safe random-access output with unique-byte progress accounting.
/// The file is not preallocated; only bytes successfully written are counted.
class PositionedOutput final {
public:
    explicit PositionedOutput(const std::filesystem::path& path);
    ~PositionedOutput();
    PositionedOutput(const PositionedOutput&) = delete;
    PositionedOutput& operator=(const PositionedOutput&) = delete;

    void write_at(std::uint64_t offset, const void* data, std::size_t size);
    void write_at(std::uint64_t offset, const std::vector<std::uint8_t>& data) {
        write_at(offset, data.data(), data.size());
    }
    /// Flush stream buffers and request durable storage of file contents.
    void flush_durable();
    [[nodiscard]] Bytes written_bytes() const;

private:
    void record_range(std::uint64_t begin, std::uint64_t end);

    mutable std::mutex mutex_;
    std::filesystem::path path_;
    std::fstream file_;
    std::map<std::uint64_t, std::uint64_t> ranges_;
    Bytes written_bytes_ = 0;
};

} // namespace falcon
