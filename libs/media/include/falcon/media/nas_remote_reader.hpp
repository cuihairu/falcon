/**
 * @file nas_remote_reader.hpp
 * @brief MED-022 NAS remote byte reads with disconnect recovery and revocation
 *
 * Wraps an injected IByteSource (HTTP Range / WebDAV / SMB NAS adapter) with
 * per-read authorization checks, bounded reconnect retries on disconnect,
 * version consistency checks and immediate fail-closed permission revocation.
 * No socket, credential storage or filesystem access is performed here.
 */
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include <falcon/media/byte_source.hpp>
#include <falcon/media/media_access_policy.hpp>

namespace falcon::media {

enum class NasSessionStatus {
    Connected,
    Disconnected,
    Revoked,
};

struct NasConnectionConfig {
    std::string nas_id;
    std::string content_id;
    MediaIdentity identity;
    std::uint64_t content_version = 1u;
    std::uint64_t total_size = 0u;
    std::uint32_t max_reconnect_attempts = 3u;
    std::uint64_t generation = 0u;
};

struct NasReadOutcome {
    ByteReadStatus status = ByteReadStatus::Unavailable;
    std::uint32_t bytes_read = 0u;
    std::uint32_t reconnect_attempts = 0u;
    std::uint64_t resumed_from_offset = 0u;
    std::string reason_code;
};

class NasRemoteReader {
public:
    NasRemoteReader(IByteSource& upstream,
                    const MediaAccessRegistry& access,
                    NasConnectionConfig config,
                    std::function<bool()> reconnect = {});

    NasReadOutcome read_at(ByteOffset offset, ByteCount max_bytes,
                           void* destination, std::size_t capacity,
                           std::uint64_t now_epoch);

    void mark_disconnected();
    void revoke(std::uint64_t now_epoch);
    void cancel_pending_reads(std::uint64_t generation);

    [[nodiscard]] NasSessionStatus status() const noexcept { return status_; }
    [[nodiscard]] std::uint64_t last_verified_offset() const noexcept {
        return last_verified_offset_;
    }
    [[nodiscard]] std::uint32_t upstream_calls() const noexcept {
        return upstream_calls_;
    }
    [[nodiscard]] std::uint32_t reconnect_count() const noexcept {
        return reconnect_count_;
    }
    [[nodiscard]] std::uint64_t revoked_at_epoch() const noexcept {
        return revoked_at_epoch_;
    }

private:
    NasReadOutcome deny(const char* reason, ByteReadStatus status,
                        std::uint64_t epoch);

    IByteSource& upstream_;
    const MediaAccessRegistry& access_;
    NasConnectionConfig config_;
    std::function<bool()> reconnect_;
    NasSessionStatus status_ = NasSessionStatus::Connected;
    std::uint64_t last_verified_offset_ = 0u;
    std::uint64_t revoked_at_epoch_ = 0u;
    std::uint32_t upstream_calls_ = 0u;
    std::uint32_t reconnect_count_ = 0u;
};

} // namespace falcon::media
