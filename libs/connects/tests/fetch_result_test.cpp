// DLC-092：代取结果去重回归。
// 验收：并发提交相同租约、迟到旧租约及越界数据，仅有效范围写入一次且只统计一次。
#include <falcon/connects/fetch_result.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

namespace connects = falcon::connects;

namespace {

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

std::pair<std::shared_ptr<std::int64_t>, std::function<std::int64_t()>>
make_clock(std::int64_t start_ms) {
    auto now = std::make_shared<std::int64_t>(start_ms);
    return {now, [now] { return *now; }};
}

std::vector<std::uint8_t> chunk(std::uint8_t first, std::size_t size) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(static_cast<std::uint8_t>(first + i));
    }
    return out;
}

}  // namespace

TEST(ConnectsFetchResultTest, DuplicateChunksCommitOnce) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    const auto& requester = ids[0].public_key;
    const auto& assistant = ids[1].public_key;
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(requester, assistant,
                                  connects::Capability::kFileTransfer, grant));

    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(requester, assistant, {"result-scope", 100, 8},
                              lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    std::vector<std::uint8_t> written;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t offset,
                       const std::vector<std::uint8_t>& bytes) {
            ++writes;
            EXPECT_EQ(offset, 100u);
            written = bytes;
            return true;
        });

    const auto first_half = chunk(0x10, 4);
    const auto second_half = chunk(0x14, 4);
    EXPECT_EQ(committer.submit(assistant, lease.lease_id, 100, first_half),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(committer.submit(assistant, lease.lease_id, 100, first_half),
              connects::SubmitStatus::kDuplicate);
    EXPECT_EQ(committer.submit(assistant, lease.lease_id, 104, second_half),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(writes, 1);
    EXPECT_EQ(committer.commit_count(), 1u);
    EXPECT_EQ(committer.received_bytes(lease.lease_id), 8u);

    auto expected = first_half;
    expected.insert(expected.end(), second_half.begin(), second_half.end());
    EXPECT_EQ(written, expected);

    EXPECT_EQ(committer.submit(assistant, lease.lease_id, 100, first_half),
              connects::SubmitStatus::kCommitted);
    EXPECT_EQ(writes, 1);
    EXPECT_EQ(committer.commit_count(), 1u);
}

TEST(ConnectsFetchResultTest, OutOfRangeChunksAreRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"bounds-scope", 50, 4}, lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        });

    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 49,
                               chunk(0x01, 1)),
              connects::SubmitStatus::kOutOfRange);
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 54,
                               chunk(0x01, 1)),
              connects::SubmitStatus::kOutOfRange);
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 51,
                               chunk(0x01, 5)),
              connects::SubmitStatus::kOutOfRange);
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 50, {}),
              connects::SubmitStatus::kOutOfRange);
    EXPECT_EQ(writes, 0);
    EXPECT_EQ(committer.received_bytes(lease.lease_id), 0u);
}

TEST(ConnectsFetchResultTest, LateLeaseAfterExpiryIsRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));

    auto [clock, now] = make_clock(13000000);
    connects::DelegatedFetchAuthority authority(
        permissions, std::chrono::milliseconds(500), now);
    connects::FetchScope scope{"late-scope", 0, 4};
    connects::FetchLease old_lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key, scope,
                              old_lease),
              connects::ClaimStatus::kOk);

    *clock += 501;
    connects::FetchLease new_lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key, scope,
                              new_lease),
              connects::ClaimStatus::kOk);
    EXPECT_GT(new_lease.lease_id, old_lease.lease_id);

    int writes = 0;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        });

    EXPECT_EQ(committer.submit(ids[1].public_key, old_lease.lease_id, 0,
                               chunk(0x01, 4)),
              connects::SubmitStatus::kStaleLease);
    EXPECT_EQ(committer.submit(ids[1].public_key, new_lease.lease_id, 0,
                               chunk(0x02, 4)),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(writes, 1);
    EXPECT_EQ(committer.commit_count(), 1u);
}

TEST(ConnectsFetchResultTest, RevokedLeaseCannotBeReusedAfterRegrant) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchScope scope{"revoke-result-scope", 0, 2};
    connects::FetchLease old_lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key, scope,
                              old_lease),
              connects::ClaimStatus::kOk);

    connects::PermissionRecord revoke;
    ASSERT_TRUE(permissions.revoke(ids[0].public_key, ids[1].public_key,
                                   revoke));
    connects::PermissionRecord regrant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer,
                                  regrant));
    connects::FetchLease new_lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key, scope,
                              new_lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        });

    EXPECT_EQ(committer.submit(ids[1].public_key, old_lease.lease_id, 0,
                               chunk(0xAA, 2)),
              connects::SubmitStatus::kStaleLease);
    EXPECT_EQ(committer.submit(ids[2].public_key, new_lease.lease_id, 0,
                               chunk(0xBB, 2)),
              connects::SubmitStatus::kInvalidLease);
    EXPECT_EQ(committer.submit(ids[1].public_key, new_lease.lease_id, 0,
                               chunk(0xBB, 2)),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(writes, 1);
}

TEST(ConnectsFetchResultTest, WriteFailureDoesNotCountAsCommit) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"write-fail-scope", 0, 2}, lease),
              connects::ClaimStatus::kOk);

    bool should_fail = true;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            return !should_fail;
        });
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 0,
                               chunk(0x01, 2)),
              connects::SubmitStatus::kWriteFailed);
    EXPECT_EQ(committer.commit_count(), 0u);
}

TEST(ConnectsFetchResultTest, ForgedLeaseScopeIsRejected) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"forged-scope", 10, 4}, lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        });

    auto shifted = lease;
    shifted.scope.offset += 1;
    EXPECT_EQ(committer.submit_lease(shifted, ids[1].public_key, 10,
                                     chunk(0x01, 4)),
              connects::SubmitStatus::kInvalidLease);
    auto resized = lease;
    resized.scope.length += 1;
    EXPECT_EQ(committer.submit_lease(resized, ids[1].public_key, 10,
                                     chunk(0x01, 4)),
              connects::SubmitStatus::kInvalidLease);
    EXPECT_EQ(writes, 0);
}

TEST(ConnectsFetchResultTest, DuplicateRetryAfterFailedCommitRetriesSink) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"retry-commit", 0, 4}, lease),
              connects::ClaimStatus::kOk);

    bool sink_ready = false;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            return sink_ready;
        });
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 0,
                               chunk(0x01, 4)),
              connects::SubmitStatus::kWriteFailed);
    EXPECT_EQ(committer.commit_count(), 0u);
    sink_ready = true;
    // Every byte is already buffered: retrying the duplicate chunk commits.
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 0,
                               chunk(0x01, 4)),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(committer.commit_count(), 1u);
}

TEST(ConnectsFetchResultTest, PersistFailureLeavesChunkUnreceived) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"persist-fail", 0, 4}, lease),
              connects::ClaimStatus::kOk);

    connects::DelegatedFetchResultCommitter committer(
        authority,
        [](std::uint64_t, const std::vector<std::uint8_t>&) { return true; },
        [](std::uint64_t, const std::vector<std::uint8_t>&) { return false; });
    EXPECT_EQ(committer.submit(ids[1].public_key, lease.lease_id, 0,
                               chunk(0x01, 4)),
              connects::SubmitStatus::kWriteFailed);
    EXPECT_EQ(committer.received_bytes(lease.lease_id), 0u);
    EXPECT_EQ(committer.commit_count(), 0u);
}
