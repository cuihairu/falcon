/**
 * @file byte_source.hpp
 * @brief MED-001 Stream 读取层：按偏移的字节读取接口与结果语义
 *
 * 本层只描述「读字节」，不依赖 Cache、Content 清单、播放策略或 Swarm。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>

namespace falcon::media {

using ByteOffset = std::uint64_t;
using ByteCount = std::uint64_t;
using DeadlineMs = std::uint64_t;

enum class ByteReadStatus {
    Ok,
    ShortRead,
    Unavailable,
    Timeout,
    Cancelled,
    Eof,
    VersionChanged,
};

struct ByteReadRequest {
    ByteOffset offset = 0;
    ByteCount max_bytes = 0;
    /// Relative millisecond budget for this call; 0 means no wait allowed.
    DeadlineMs deadline_ms = 0;
    /// Read generation; cancel_pending_reads(g) cancels generations <= g.
    std::uint64_t generation = 0;
    std::uint64_t expected_version = 0;
};

struct ByteReadResult {
    ByteReadStatus status = ByteReadStatus::Unavailable;
    ByteCount bytes_read = 0;
    std::uint64_t observed_version = 0;
};

/// 纯 Stream 读取层：调用方自行提供缓冲区，接口不携带缓存或来源语义。
class IByteSource {
public:
    virtual ~IByteSource() = default;
    virtual ByteReadResult read_at(const ByteReadRequest& request,
                                   void* destination,
                                   std::size_t destination_capacity) = 0;
    virtual void cancel_pending_reads(std::uint64_t generation) = 0;
    virtual bool supports_random_access() const = 0;
};

/// 与具体传输无关的请求参数校验，供各 Stream 实现复用。
inline bool is_valid_read_request(const ByteReadRequest& request,
                                  const void* destination,
                                  std::size_t destination_capacity) {
    return request.max_bytes > 0 && destination != nullptr &&
           destination_capacity > 0 &&
           request.max_bytes <= static_cast<ByteCount>(destination_capacity) &&
           request.offset <= std::numeric_limits<ByteOffset>::max() - request.max_bytes;
}

} // namespace falcon::media
