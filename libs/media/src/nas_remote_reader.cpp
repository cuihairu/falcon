/**
 * @file nas_remote_reader.cpp
 * @brief MED-022 NAS remote byte read implementation
 */
#include <falcon/media/nas_remote_reader.hpp>

#include <limits>

namespace falcon::media {
namespace {

const char* access_reason_code(MediaAccessDecision decision) {
    switch (decision) {
        case MediaAccessDecision::InvalidIdentity: return "invalid_identity";
        case MediaAccessDecision::NoMatchingGrant: return "no_matching_grant";
        case MediaAccessDecision::NoReadGrant: return "no_read_grant";
        case MediaAccessDecision::ExpiredGrant: return "expired_grant";
        default: return "access_denied";
    }
}

} // namespace

NasRemoteReader::NasRemoteReader(IByteSource& upstream,
                                 const MediaAccessRegistry& access,
                                 NasConnectionConfig config,
                                 std::function<bool()> reconnect)
    : upstream_(upstream),
      access_(access),
      config_(std::move(config)),
      reconnect_(std::move(reconnect)) {
    if (config_.max_reconnect_attempts == 0u) {
        config_.max_reconnect_attempts = 1u;
    }
}

NasReadOutcome NasRemoteReader::deny(const char* reason, ByteReadStatus status,
                                     std::uint64_t epoch) {
    NasReadOutcome outcome;
    outcome.status = status;
    outcome.reason_code = reason;
    outcome.resumed_from_offset = last_verified_offset_;
    if (status_ != NasSessionStatus::Revoked) {
        status_ = NasSessionStatus::Revoked;
        revoked_at_epoch_ = epoch;
        upstream_.cancel_pending_reads(config_.generation);
    }
    return outcome;
}

NasReadOutcome NasRemoteReader::read_at(ByteOffset offset, ByteCount max_bytes,
                                        void* destination,
                                        std::size_t capacity,
                                        std::uint64_t now_epoch) {
    NasReadOutcome outcome;
    outcome.resumed_from_offset = last_verified_offset_;
    if (status_ == NasSessionStatus::Revoked) {
        outcome.status = ByteReadStatus::Unavailable;
        outcome.reason_code = "permission_revoked";
        return outcome;
    }
    const auto auth = access_.check_read(
        config_.identity, config_.content_id, now_epoch);
    if (!auth.ok()) {
        return deny((std::string("permission_") +
                     access_reason_code(auth.decision)).c_str(),
                    ByteReadStatus::Unavailable, now_epoch);
    }
    if (max_bytes == 0 || destination == nullptr || capacity == 0 ||
        max_bytes > static_cast<ByteCount>(capacity) ||
        config_.total_size == 0 ||
        offset >= config_.total_size ||
        max_bytes > config_.total_size - offset) {
        outcome.status = ByteReadStatus::Unavailable;
        outcome.reason_code = "invalid_nas_range";
        return outcome;
    }
    if (offset > std::numeric_limits<ByteOffset>::max() - max_bytes) {
        outcome.status = ByteReadStatus::Unavailable;
        outcome.reason_code = "invalid_nas_range";
        return outcome;
    }

    ByteReadRequest request;
    request.offset = offset;
    request.max_bytes = max_bytes;
    request.deadline_ms = 0;
    request.expected_version = config_.content_version;

    for (std::uint32_t attempt = 0;
         attempt <= config_.max_reconnect_attempts; ++attempt) {
        request.generation = ++config_.generation;
        ++upstream_calls_;
        const ByteReadResult result =
            upstream_.read_at(request, destination, capacity);
        if (result.status == ByteReadStatus::Unavailable ||
            result.status == ByteReadStatus::Timeout) {
            status_ = NasSessionStatus::Disconnected;
            if (attempt == config_.max_reconnect_attempts) {
                outcome.status = result.status;
                outcome.reason_code = "disconnect_exhausted";
                outcome.reconnect_attempts = attempt;
                return outcome;
            }
            if (reconnect_ && !reconnect_()) {
                outcome.status = result.status;
                outcome.reason_code = "reconnect_rejected";
                outcome.reconnect_attempts = attempt;
                return outcome;
            }
            ++reconnect_count_;
            status_ = NasSessionStatus::Connected;
            outcome.reconnect_attempts = attempt + 1u;
            continue;
        }
        if (result.status != ByteReadStatus::Ok) {
            outcome.status = result.status;
            outcome.reason_code = "upstream_read_failed";
            outcome.reconnect_attempts = attempt;
            return outcome;
        }
        if (result.observed_version != 0 &&
            result.observed_version != config_.content_version) {
            outcome.status = ByteReadStatus::VersionChanged;
            outcome.reason_code = "content_version_changed";
            outcome.reconnect_attempts = attempt;
            return outcome;
        }
        if (result.bytes_read > max_bytes) {
            outcome.status = ByteReadStatus::Unavailable;
            outcome.reason_code = "upstream_overrun";
            return outcome;
        }
        status_ = NasSessionStatus::Connected;
        last_verified_offset_ = offset + result.bytes_read;
        outcome.status = ByteReadStatus::Ok;
        outcome.bytes_read = static_cast<std::uint32_t>(result.bytes_read);
        outcome.reconnect_attempts = attempt;
        outcome.reason_code = "ok";
        return outcome;
    }
    outcome.status = ByteReadStatus::Unavailable;
    outcome.reason_code = "disconnect_exhausted";
    return outcome;
}

void NasRemoteReader::mark_disconnected() {
    if (status_ != NasSessionStatus::Revoked) {
        status_ = NasSessionStatus::Disconnected;
    }
}

void NasRemoteReader::revoke(std::uint64_t now_epoch) {
    if (status_ != NasSessionStatus::Revoked) {
        status_ = NasSessionStatus::Revoked;
        revoked_at_epoch_ = now_epoch;
        upstream_.cancel_pending_reads(config_.generation);
    }
}

void NasRemoteReader::cancel_pending_reads(std::uint64_t generation) {
    if (generation > config_.generation) config_.generation = generation;
    upstream_.cancel_pending_reads(generation);
}

} // namespace falcon::media
