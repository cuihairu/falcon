/**
 * @file nas_remote_reader_test.cpp
 * @brief MED-022 NAS remote read recovery and revocation tests
 */
#include <falcon/media/nas_remote_reader.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

namespace {

using namespace falcon::media;

class MockNasByteSource : public IByteSource {
public:
    explicit MockNasByteSource(std::size_t size) : payload_(size) {
        for (std::size_t i = 0; i < size; ++i) {
            payload_[i] = static_cast<std::uint8_t>((i * 17u + 3u) & 0xffu);
        }
    }
    int fail_first_calls = 0;
    bool always_fail = false;
    std::uint64_t version = 1u;
    std::uint32_t calls = 0u;
    std::uint32_t cancels = 0u;

    ByteReadResult read_at(const ByteReadRequest& request,
                           void* destination,
                           std::size_t destination_capacity) override {
        ++calls;
        if (always_fail || fail_first_calls > 0) {
            if (fail_first_calls > 0) --fail_first_calls;
            return {ByteReadStatus::Timeout, 0u, version};
        }
        if (request.offset >= payload_.size() ||
            request.max_bytes > destination_capacity) {
            return {ByteReadStatus::Unavailable, 0u, version};
        }
        const std::size_t count =
            std::min<std::size_t>(request.max_bytes,
                                  payload_.size() - request.offset);
        std::memcpy(destination, payload_.data() + request.offset, count);
        return {ByteReadStatus::Ok, static_cast<ByteCount>(count), version};
    }
    void cancel_pending_reads(std::uint64_t) override { ++cancels; }
    bool supports_random_access() const override { return true; }

private:
    std::vector<std::uint8_t> payload_;
};

MediaIdentity identity() { return {"tenant-1", "account-1", "app-1"}; }

std::unique_ptr<MediaAccessRegistry> authorized_access(
    std::uint64_t expiry = 10000u) {
    auto access = std::make_unique<MediaAccessRegistry>();
    MediaGrant grant;
    grant.content_id = "nas-video-1";
    grant.may_read = true;
    grant.expires_at_epoch = expiry;
    EXPECT_TRUE(access->grant(identity(), grant));
    return access;
}

NasConnectionConfig config() {
    NasConnectionConfig cfg;
    cfg.nas_id = "nas-1";
    cfg.content_id = "nas-video-1";
    cfg.identity = identity();
    cfg.content_version = 1u;
    cfg.total_size = 256u;
    cfg.max_reconnect_attempts = 3u;
    return cfg;
}

} // namespace

TEST(NasRemoteReaderTest, AuthorizedReadsTrackVerifiedOffset) {
    MockNasByteSource upstream(256u);
    const auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config());
    std::uint8_t buffer[32];
    const auto out = reader.read_at(64u, 32u, buffer, sizeof(buffer), 100u);
    ASSERT_EQ(out.status, ByteReadStatus::Ok);
    EXPECT_EQ(out.bytes_read, 32u);
    EXPECT_EQ(out.reason_code, "ok");
    EXPECT_EQ(reader.last_verified_offset(), 96u);
    EXPECT_EQ(upstream.calls, 1u);
    for (std::uint32_t i = 0; i < 32u; ++i) {
        EXPECT_EQ(buffer[i], static_cast<std::uint8_t>(((64u + i) * 17u + 3u) & 0xffu));
    }
}

TEST(NasRemoteReaderTest, TransientDisconnectResumesAtSameOffset) {
    MockNasByteSource upstream(256u);
    upstream.fail_first_calls = 2;
    const auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config());
    std::uint8_t buffer[32];
    const auto out = reader.read_at(128u, 32u, buffer, sizeof(buffer), 100u);
    ASSERT_EQ(out.status, ByteReadStatus::Ok) << out.reason_code;
    EXPECT_EQ(out.bytes_read, 32u);
    EXPECT_EQ(out.reconnect_attempts, 2u);
    EXPECT_EQ(reader.reconnect_count(), 2u);
    EXPECT_EQ(reader.upstream_calls(), 3u);
    EXPECT_EQ(reader.last_verified_offset(), 160u);
    EXPECT_EQ(reader.status(), NasSessionStatus::Connected);
}

TEST(NasRemoteReaderTest, PersistentDisconnectReturnsExplicitExhaustion) {
    MockNasByteSource upstream(256u);
    upstream.always_fail = true;
    const auto access = authorized_access();
    auto cfg = config();
    cfg.max_reconnect_attempts = 2u;
    NasRemoteReader reader(upstream, *access, cfg);
    std::uint8_t buffer[32];
    const auto out = reader.read_at(0u, 32u, buffer, sizeof(buffer), 100u);
    EXPECT_EQ(out.status, ByteReadStatus::Timeout);
    EXPECT_EQ(out.reason_code, "disconnect_exhausted");
    EXPECT_EQ(out.bytes_read, 0u);
    EXPECT_EQ(reader.upstream_calls(), 3u);
    EXPECT_EQ(reader.reconnect_count(), 2u);
    EXPECT_EQ(reader.status(), NasSessionStatus::Disconnected);
}

TEST(NasRemoteReaderTest, ReconnectRejectionStopsRetry) {
    MockNasByteSource upstream(256u);
    upstream.fail_first_calls = 1;
    const auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config(), [] { return false; });
    std::uint8_t buffer[32];
    const auto out = reader.read_at(0u, 32u, buffer, sizeof(buffer), 100u);
    EXPECT_EQ(out.reason_code, "reconnect_rejected");
    EXPECT_EQ(reader.upstream_calls(), 1u);
    EXPECT_EQ(reader.reconnect_count(), 0u);
}

TEST(NasRemoteReaderTest, PermissionRevocationImmediatelyDeniesWithZeroUpstreamCalls) {
    MockNasByteSource upstream(256u);
    auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config());
    std::uint8_t buffer[32];
    ASSERT_EQ(reader.read_at(0u, 32u, buffer, sizeof(buffer), 100u).status,
              ByteReadStatus::Ok);
    const std::uint32_t calls_before = upstream.calls;

    access->revoke(identity(), "nas-video-1");
    const auto denied = reader.read_at(32u, 32u, buffer, sizeof(buffer), 200u);
    EXPECT_EQ(denied.status, ByteReadStatus::Unavailable);
    EXPECT_EQ(denied.reason_code, "permission_no_matching_grant");
    EXPECT_EQ(denied.bytes_read, 0u);
    EXPECT_EQ(reader.status(), NasSessionStatus::Revoked);
    EXPECT_EQ(reader.revoked_at_epoch(), 200u);
    EXPECT_EQ(upstream.calls, calls_before);
    EXPECT_GE(upstream.cancels, 1u);

    const auto still_denied = reader.read_at(0u, 16u, buffer, sizeof(buffer), 210u);
    EXPECT_EQ(still_denied.reason_code, "permission_revoked");
    EXPECT_EQ(upstream.calls, calls_before);
}

TEST(NasRemoteReaderTest, RevokeAllForAccountDeniesAcrossSessions) {
    MockNasByteSource upstream(256u);
    auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config());
    std::uint8_t buffer[16];
    ASSERT_EQ(reader.read_at(0u, 16u, buffer, sizeof(buffer), 100u).status,
              ByteReadStatus::Ok);
    const std::uint32_t calls_before = upstream.calls;
    access->revoke_all_for_account("tenant-1", "account-1");
    const auto out = reader.read_at(16u, 16u, buffer, sizeof(buffer), 150u);
    EXPECT_EQ(out.status, ByteReadStatus::Unavailable);
    EXPECT_EQ(reader.status(), NasSessionStatus::Revoked);
    EXPECT_EQ(upstream.calls, calls_before);
}

TEST(NasRemoteReaderTest, VersionChangeAndInvalidRangeRejected) {
    MockNasByteSource upstream(256u);
    const auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config());
    std::uint8_t buffer[32];
    EXPECT_EQ(reader.read_at(250u, 32u, buffer, sizeof(buffer), 100u).reason_code,
              "invalid_nas_range");
    EXPECT_EQ(upstream.calls, 0u);

    upstream.version = 2u;
    const auto changed = reader.read_at(0u, 32u, buffer, sizeof(buffer), 100u);
    EXPECT_EQ(changed.status, ByteReadStatus::VersionChanged);
    EXPECT_EQ(changed.reason_code, "content_version_changed");
    EXPECT_EQ(changed.bytes_read, 0u);
}

TEST(NasRemoteReaderTest, ExplicitRevokeCancelsPendingReadsAndBlocksUpstream) {
    MockNasByteSource upstream(256u);
    const auto access = authorized_access();
    NasRemoteReader reader(upstream, *access, config());
    reader.revoke(300u);
    std::uint8_t buffer[16];
    const auto out = reader.read_at(0u, 16u, buffer, sizeof(buffer), 310u);
    EXPECT_EQ(out.reason_code, "permission_revoked");
    EXPECT_EQ(upstream.calls, 0u);
    EXPECT_EQ(upstream.cancels, 1u);
    EXPECT_EQ(reader.revoked_at_epoch(), 300u);
}
