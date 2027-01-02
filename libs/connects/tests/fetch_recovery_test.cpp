// DLC-093：目标节点崩溃后的租约失效与未持久化区间重派。
// 验收：重启更换代次，旧助手无法写回，仅重新派发未持久化区间。
#include <falcon/connects/fetch_recovery.hpp>
#include <falcon/connects/fetch_result.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <vector>

namespace connects = falcon::connects;

namespace {

connects::DeviceIdentity make_identity() {
    connects::IdentityLoadResult loaded;
    connects::load_or_create_identity("", loaded);
    return loaded.identity;
}

std::vector<std::uint8_t> bytes(std::uint8_t first, std::size_t size) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i < size; ++i) {
        out.push_back(static_cast<std::uint8_t>(first + i));
    }
    return out;
}

}  // namespace

TEST(ConnectsFetchRecoveryTest, RestartChangesGenerationAndRejectsOldLease) {
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));

    auto first_authority =
        std::make_unique<connects::DelegatedFetchAuthority>(permissions);
    const auto first_generation = first_authority->generation();
    connects::FetchLease old_lease;
    ASSERT_EQ(first_authority->claim(ids[0].public_key, ids[1].public_key,
                                     {"restart-scope", 0, 4}, old_lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    connects::DelegatedFetchResultCommitter first_committer(
        *first_authority,
        [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        });
    ASSERT_EQ(first_committer.submit_lease(old_lease, ids[1].public_key, 0,
                                           bytes(0x01, 4)),
              connects::SubmitStatus::kOk);

    first_authority.reset();  // 模拟目标节点崩溃后重启
    auto second_authority =
        std::make_unique<connects::DelegatedFetchAuthority>(permissions);
    EXPECT_NE(second_authority->generation(), first_generation);

    connects::DelegatedFetchResultCommitter second_committer(
        *second_authority,
        [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        });
    EXPECT_EQ(second_committer.submit_lease(old_lease, ids[1].public_key, 0,
                                            bytes(0x02, 4)),
              connects::SubmitStatus::kStaleLease);
    EXPECT_EQ(writes, 1);
}

TEST(ConnectsFetchRecoveryTest, LeadingGapBeforePersistedRangeIsRedispatched) {
    connects::FetchProgressLedger ledger;
    ASSERT_TRUE(ledger.mark_persisted("scope-gap", 4, 4));
    const auto missing = ledger.missing_ranges("scope-gap", 0, 8);
    ASSERT_EQ(missing.size(), 1u);
    EXPECT_EQ(missing[0].offset, 0u);
    EXPECT_EQ(missing[0].length, 4u);
}

TEST(ConnectsFetchRecoveryTest, OnlyUnpersistedRangesAreRedispatched) {
    connects::FetchProgressLedger ledger;
    ASSERT_TRUE(ledger.mark_persisted("scope-a", 0, 4));

    auto missing = ledger.missing_ranges("scope-a", 0, 8);
    ASSERT_EQ(missing.size(), 1u);
    EXPECT_EQ(missing[0].offset, 4u);
    EXPECT_EQ(missing[0].length, 4u);

    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));
    connects::DelegatedFetchAuthority authority(permissions);
    connects::FetchLease lease;
    ASSERT_EQ(authority.claim(ids[0].public_key, ids[1].public_key,
                              {"scope-a", missing[0].offset,
                               missing[0].length},
                              lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    connects::DelegatedFetchResultCommitter committer(
        authority, [&](std::uint64_t offset,
                       const std::vector<std::uint8_t>& payload) {
            ++writes;
            return ledger.mark_persisted("scope-a", offset, payload.size());
        });
    EXPECT_EQ(committer.submit_lease(lease, ids[1].public_key,
                                     missing[0].offset, bytes(0x10, 4)),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(writes, 1);
    EXPECT_EQ(ledger.persisted_bytes("scope-a"), 8u);
    EXPECT_TRUE(ledger.missing_ranges("scope-a", 0, 8).empty());
}

TEST(ConnectsFetchRecoveryTest, CrashAfterPartialPersistRedispatchesRemainder) {
    connects::FetchProgressLedger ledger;
    const std::vector<connects::DeviceIdentity> ids = {
        make_identity(), make_identity(), make_identity()};
    connects::PermissionHub permissions(ids);
    connects::PermissionRecord grant;
    ASSERT_TRUE(permissions.grant(ids[0].public_key, ids[1].public_key,
                                  connects::Capability::kFileTransfer, grant));

    connects::DelegatedFetchAuthority first_authority(permissions);
    connects::FetchLease old_lease;
    ASSERT_EQ(first_authority.claim(ids[0].public_key, ids[1].public_key,
                                    {"crash-scope", 0, 8}, old_lease),
              connects::ClaimStatus::kOk);

    int writes = 0;
    connects::DelegatedFetchResultCommitter first_committer(
        first_authority,
        [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        },
        [&](std::uint64_t offset,
            const std::vector<std::uint8_t>& payload) {
            return ledger.mark_persisted("crash-scope", offset,
                                         payload.size());
        });
    ASSERT_EQ(first_committer.submit_lease(old_lease, ids[1].public_key, 0,
                                           bytes(0x20, 4)),
              connects::SubmitStatus::kOk);
    ASSERT_EQ(ledger.persisted_bytes("crash-scope"), 4u);

    connects::DelegatedFetchAuthority restarted_authority(permissions);
    auto missing = ledger.missing_ranges("crash-scope", 0, 8);
    ASSERT_EQ(missing.size(), 1u);
    EXPECT_EQ(missing[0].offset, 4u);
    EXPECT_EQ(missing[0].length, 4u);

    connects::FetchLease new_lease;
    ASSERT_EQ(restarted_authority.claim(
                  ids[0].public_key, ids[1].public_key,
                  {"crash-scope", missing[0].offset, missing[0].length},
                  new_lease),
              connects::ClaimStatus::kOk);
    EXPECT_NE(new_lease.lease_id, old_lease.lease_id);

    connects::DelegatedFetchResultCommitter restarted_committer(
        restarted_authority,
        [&](std::uint64_t, const std::vector<std::uint8_t>&) {
            ++writes;
            return true;
        },
        [&](std::uint64_t offset,
            const std::vector<std::uint8_t>& payload) {
            return ledger.mark_persisted("crash-scope", offset,
                                         payload.size());
        });
    EXPECT_EQ(restarted_committer.submit_lease(old_lease, ids[1].public_key, 0,
                                               bytes(0x30, 4)),
              connects::SubmitStatus::kStaleLease);
    EXPECT_EQ(restarted_committer.submit_lease(
                  new_lease, ids[1].public_key, missing[0].offset,
                  bytes(0x24, 4)),
              connects::SubmitStatus::kOk);
    EXPECT_EQ(writes, 1) << "部分持久化不算最终写入；只有重派区间完成时才提交一次";
    EXPECT_TRUE(ledger.missing_ranges("crash-scope", 0, 8).empty());
}

TEST(ConnectsFetchRecoveryTest, LedgerMergesOverlappingRanges) {
    connects::FetchProgressLedger ledger;
    ASSERT_TRUE(ledger.mark_persisted("merge-scope", 0, 4));
    ASSERT_TRUE(ledger.mark_persisted("merge-scope", 2, 4));

    const auto ranges = ledger.persisted_ranges("merge-scope");
    ASSERT_EQ(ranges.size(), 1u);
    EXPECT_EQ(ranges[0].offset, 0u);
    EXPECT_EQ(ranges[0].length, 6u);

    const auto missing = ledger.missing_ranges("merge-scope", 0, 8);
    ASSERT_EQ(missing.size(), 1u);
    EXPECT_EQ(missing[0].offset, 6u);
    EXPECT_EQ(missing[0].length, 2u);

    EXPECT_FALSE(ledger.mark_persisted("merge-scope", 8, 0));
    EXPECT_FALSE(ledger.mark_persisted("merge-scope", UINT64_MAX, 1));
}
