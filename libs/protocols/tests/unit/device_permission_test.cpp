/**
 * @file device_permission_test.cpp
 * @brief 按设备授权（DDC-008）：default-deny 门控 + 版本门复制态用例
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include <falcon/protocols/net/device_permission.hpp>

#include <gtest/gtest.h>

#include <cstdint>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace falcon::net {
namespace {

using Snapshot = DevicePermissionStore::Snapshot;

// 设备码：64 hex 小写，按 tag 程序生成（手抄长串必错的教训）
std::string device_hex(unsigned char tag)
{
    static const char kDigits[] = "0123456789abcdef";
    std::string out;
    out.reserve(64);
    for (int i = 0; i < 32; ++i) {
        out.push_back(kDigits[(tag >> 4) & 0x0f]);
        out.push_back(kDigits[tag & 0x0f]);
    }
    return out;
}

std::string upper_copy(const std::string& id)
{
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        out.push_back(c >= 'a' && c <= 'f' ? static_cast<char>(c - ('a' - 'A')) : c);
    }
    return out;
}

/// C++17 无默认化比较：逐项（与 grants() 导出序无关的集合语义由断言保证）
struct GrantView {
    std::string peer_id;
    DeviceCapability capability = DeviceCapability::kSync;
    std::int64_t granted_at = 0;
    std::string granted_by;

    bool operator==(const GrantView& other) const
    {
        return peer_id == other.peer_id && capability == other.capability
               && granted_at == other.granted_at && granted_by == other.granted_by;
    }
};

GrantView to_view(const DeviceGrant& grant)
{
    return GrantView{grant.peer_id, grant.capability, grant.granted_at, grant.granted_by};
}

std::vector<GrantView> to_view(const std::vector<DeviceGrant>& grants)
{
    std::vector<GrantView> out;
    out.reserve(grants.size());
    for (const DeviceGrant& grant : grants) {
        out.push_back(to_view(grant));
    }
    return out;
}

/// 版本链构造器（op/peer/capability/version/actor/at）
PermissionChange make_change(PermissionChange::Op op,
                             const std::string& peer,
                             DeviceCapability capability,
                             std::int64_t version,
                             const std::string& actor,
                             std::int64_t at = 100)
{
    PermissionChange change;
    change.op = op;
    change.peer_id = peer;
    change.capability = capability;
    change.version = version;
    change.actor_id = actor;
    change.at = at;
    return change;
}

/// 注入时钟的夹具：alice 为本设备（授权发起方），bob/carol 为对端设备
class DevicePermissionTest : public ::testing::Test {
protected:
    DevicePermissionTest()
        : alice_(device_hex(0xA1)),
          bob_(device_hex(0xB2)),
          carol_(device_hex(0xC3))
    {
    }

    std::function<std::int64_t()> clock()
    {
        return [this] { return now_; };
    }

    std::int64_t now_ = 1000;
    std::string alice_, bob_, carol_;
};

/* ------------------------------------------------------------------ */
/* default-deny 门控（验收：仅接受获准设备的同步数据）                    */
/* ------------------------------------------------------------------ */

TEST_F(DevicePermissionTest, DefaultDeniesEverything)
{
    DevicePermissionStore perms(clock());
    EXPECT_FALSE(perms.check(alice_, DeviceCapability::kSync));
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kSync));
    // 未知设备 / 其它能力同样拒绝
    EXPECT_FALSE(perms.check(device_hex(0xE5), DeviceCapability::kFileTransfer));
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kStorageBrowse));
}

TEST_F(DevicePermissionTest, GrantEnablesOnlyThatPeerCapability)
{
    DevicePermissionStore perms(clock());
    perms.grant(bob_, DeviceCapability::kSync, alice_);
    EXPECT_TRUE(perms.check(bob_, DeviceCapability::kSync));
    // 同一 peer 的其它能力未授权
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kFileTransfer));
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kNasTaskManage));
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kStorageBrowse));
    // 其它设备仍然被拒
    EXPECT_FALSE(perms.check(carol_, DeviceCapability::kSync));
}

/* ------------------------------------------------------------------ */
/* 授予/撤销（验收：撤权后拒绝新同步操作）                               */
/* ------------------------------------------------------------------ */

TEST_F(DevicePermissionTest, RevokeDeniesNewOpsImmediately)
{
    DevicePermissionStore perms(clock());
    perms.grant(bob_, DeviceCapability::kSync, alice_);
    EXPECT_TRUE(perms.check(bob_, DeviceCapability::kSync));

    const PermissionChange revoke = perms.revoke(bob_, DeviceCapability::kSync, alice_);
    EXPECT_EQ(2, revoke.version);
    EXPECT_EQ(PermissionChange::Op::kRevoke, revoke.op);
    EXPECT_EQ(bob_, revoke.peer_id);
    EXPECT_EQ(alice_, revoke.actor_id);
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kSync));
}

TEST_F(DevicePermissionTest, ReGrantAfterRevokeWorks)
{
    DevicePermissionStore perms(clock());
    perms.grant(bob_, DeviceCapability::kSync, alice_);
    perms.revoke(bob_, DeviceCapability::kSync, alice_);
    const PermissionChange regrant = perms.grant(bob_, DeviceCapability::kSync, alice_);
    EXPECT_EQ(3, regrant.version);
    EXPECT_EQ(PermissionChange::Op::kGrant, regrant.op);
    EXPECT_TRUE(perms.check(bob_, DeviceCapability::kSync));
}

TEST_F(DevicePermissionTest, RevokeOfAbsentGrantThrows)
{
    DevicePermissionStore perms(clock());
    EXPECT_THROW(perms.revoke(bob_, DeviceCapability::kSync, alice_),
                 std::invalid_argument);
}

TEST_F(DevicePermissionTest, DuplicateGrantThrows)
{
    DevicePermissionStore perms(clock());
    perms.grant(bob_, DeviceCapability::kSync, alice_);
    EXPECT_THROW(perms.grant(bob_, DeviceCapability::kSync, alice_),
                 std::invalid_argument);
}

TEST_F(DevicePermissionTest, LocalOpsCarryVersionActorAndTime)
{
    DevicePermissionStore perms(clock());
    const PermissionChange g1 = perms.grant(bob_, DeviceCapability::kSync, alice_);
    EXPECT_EQ(1, g1.version);
    EXPECT_EQ(now_, g1.at);
    const PermissionChange g2 =
        perms.grant(carol_, DeviceCapability::kFileTransfer, alice_);
    EXPECT_EQ(2, g2.version);
    EXPECT_EQ(DeviceCapability::kFileTransfer, g2.capability);

    // 在册授权带授予时刻与发起方（审计面）
    std::vector<GrantView> live = to_view(perms.grants());
    ASSERT_EQ(2u, live.size());
    std::size_t hits = 0;
    for (const GrantView& view : live) {
        if (view.peer_id == bob_) {
            ++hits;
            EXPECT_EQ(DeviceCapability::kSync, view.capability);
            EXPECT_EQ(now_, view.granted_at);
            EXPECT_EQ(alice_, view.granted_by);
        }
    }
    EXPECT_EQ(1u, hits);
}

/* ------------------------------------------------------------------ */
/* 入参校验                                                             */
/* ------------------------------------------------------------------ */

TEST_F(DevicePermissionTest, InvalidInputsThrow)
{
    DevicePermissionStore perms(clock());
    // peer 非法：长度不对 / 非 hex
    EXPECT_THROW(perms.grant("abcd", DeviceCapability::kSync, alice_),
                 std::invalid_argument);
    EXPECT_THROW(perms.grant(std::string(64, 'z'), DeviceCapability::kSync, alice_),
                 std::invalid_argument);
    EXPECT_THROW(perms.revoke("", DeviceCapability::kSync, alice_),
                 std::invalid_argument);
    // actor 空
    EXPECT_THROW(perms.grant(bob_, DeviceCapability::kSync, ""),
                 std::invalid_argument);
}

TEST_F(DevicePermissionTest, UppercasePeerIsNormalized)
{
    DevicePermissionStore perms(clock());
    perms.grant(upper_copy(bob_), DeviceCapability::kSync, alice_);
    EXPECT_TRUE(perms.check(bob_, DeviceCapability::kSync));
}

/* ------------------------------------------------------------------ */
/* 版本门（复制语义，与成员表同构）                                      */
/* ------------------------------------------------------------------ */

TEST_F(DevicePermissionTest, RemoteApplyVersionGate)
{
    DevicePermissionStore perms(clock());
    const PermissionChange c1 =
        make_change(PermissionChange::Op::kGrant, bob_, DeviceCapability::kSync, 1, alice_);

    EXPECT_EQ(ApplyPermissionStatus::kApplied, perms.apply_remote_change(c1));
    // 重投：幂等去重（先于链自洽性判定——与成员表同次序）
    EXPECT_EQ(ApplyPermissionStatus::kDuplicate, perms.apply_remote_change(c1));
    // 版本 0：结构非法
    EXPECT_EQ(ApplyPermissionStatus::kMalformed,
              perms.apply_remote_change(make_change(PermissionChange::Op::kGrant, bob_,
                                                    DeviceCapability::kSync, 0, alice_)));
    // 跳档：缺前置变更
    EXPECT_EQ(ApplyPermissionStatus::kGap,
              perms.apply_remote_change(make_change(PermissionChange::Op::kGrant, carol_,
                                                    DeviceCapability::kSync, 3, alice_)));
    EXPECT_FALSE(perms.check(carol_, DeviceCapability::kSync));
}

TEST_F(DevicePermissionTest, RemoteApplyChainConsistency)
{
    DevicePermissionStore perms(clock());
    EXPECT_EQ(ApplyPermissionStatus::kApplied,
              perms.apply_remote_change(make_change(PermissionChange::Op::kGrant, bob_,
                                                    DeviceCapability::kSync, 1, alice_)));
    // 已持有再授予（下一版本）：malformed，不入账不推进版本
    EXPECT_EQ(ApplyPermissionStatus::kMalformed,
              perms.apply_remote_change(make_change(PermissionChange::Op::kGrant, bob_,
                                                    DeviceCapability::kSync, 2, alice_)));
    // 撤销不在册的授权（下一版本）：malformed
    EXPECT_EQ(ApplyPermissionStatus::kMalformed,
              perms.apply_remote_change(make_change(PermissionChange::Op::kRevoke, carol_,
                                                    DeviceCapability::kSync, 2, alice_)));
    // 版本未推进：真实的 v2 撤销仍可入账
    EXPECT_EQ(ApplyPermissionStatus::kApplied,
              perms.apply_remote_change(make_change(PermissionChange::Op::kRevoke, bob_,
                                                    DeviceCapability::kSync, 2, alice_)));
    EXPECT_FALSE(perms.check(bob_, DeviceCapability::kSync));
}

TEST_F(DevicePermissionTest, RemoteChangeNormalizesPeer)
{
    DevicePermissionStore perms(clock());
    EXPECT_EQ(ApplyPermissionStatus::kApplied,
              perms.apply_remote_change(make_change(PermissionChange::Op::kGrant,
                                                    upper_copy(bob_),
                                                    DeviceCapability::kSync, 1, alice_)));
    EXPECT_TRUE(perms.check(bob_, DeviceCapability::kSync));
}

TEST_F(DevicePermissionTest, ReplicaConverges)
{
    // 授/撤版本链在两副本间按序应用 → 收敛（成员表复制态同构）
    DevicePermissionStore a(clock());
    a.grant(bob_, DeviceCapability::kSync, alice_);
    a.grant(carol_, DeviceCapability::kFileTransfer, alice_);
    a.revoke(bob_, DeviceCapability::kSync, alice_);

    DevicePermissionStore b(clock());
    // 变更信封里的 at 即变更方记录的授予时刻：副本据它落 granted_at，
    // 故三变更 at 与 a 的时钟（1000）同源，两副本的授权条目逐字段相等
    EXPECT_EQ(ApplyPermissionStatus::kApplied,
              b.apply_remote_change(make_change(PermissionChange::Op::kGrant, bob_,
                                                DeviceCapability::kSync, 1, alice_, now_)));
    EXPECT_EQ(ApplyPermissionStatus::kApplied,
              b.apply_remote_change(make_change(PermissionChange::Op::kGrant, carol_,
                                                DeviceCapability::kFileTransfer, 2, alice_, now_)));
    EXPECT_EQ(ApplyPermissionStatus::kApplied,
              b.apply_remote_change(make_change(PermissionChange::Op::kRevoke, bob_,
                                                DeviceCapability::kSync, 3, alice_, now_)));

    // 收敛态：只剩 carol 的 kFileTransfer 授权
    EXPECT_FALSE(b.check(bob_, DeviceCapability::kSync));
    EXPECT_TRUE(b.check(carol_, DeviceCapability::kFileTransfer));
    const auto sa = a.snapshot();
    const auto sb = b.snapshot();
    EXPECT_EQ(sa.version, sb.version);
    EXPECT_EQ(to_view(sa.grants), to_view(sb.grants));
}

/* ------------------------------------------------------------------ */
/* 快照（DDC-011 持久化 / kGap 补档数据源）                              */
/* ------------------------------------------------------------------ */

TEST_F(DevicePermissionTest, SnapshotRoundTrip)
{
    DevicePermissionStore perms(clock());
    perms.grant(bob_, DeviceCapability::kSync, alice_);
    perms.grant(carol_, DeviceCapability::kStorageBrowse, alice_);

    const auto snap = perms.snapshot();
    EXPECT_EQ(2, snap.version);
    ASSERT_EQ(2u, snap.grants.size());

    DevicePermissionStore fresh(clock());
    EXPECT_TRUE(fresh.import_snapshot(snap));
    EXPECT_TRUE(fresh.check(bob_, DeviceCapability::kSync));
    EXPECT_TRUE(fresh.check(carol_, DeviceCapability::kStorageBrowse));
    EXPECT_FALSE(fresh.check(carol_, DeviceCapability::kSync));
    EXPECT_EQ(to_view(snap.grants), to_view(fresh.grants()));
}

TEST_F(DevicePermissionTest, ImportRejectsInvalidSnapshots)
{
    DevicePermissionStore fresh(clock());

    // 重复 (peer, capability)
    DeviceGrant g;
    g.peer_id = bob_;
    g.capability = DeviceCapability::kSync;
    g.granted_at = 100;
    g.granted_by = alice_;
    Snapshot dup;
    dup.version = 1;
    dup.grants.push_back(g);
    dup.grants.push_back(g);
    EXPECT_FALSE(fresh.import_snapshot(dup));

    // 非法 peer
    Snapshot bad_peer = dup;
    bad_peer.grants.clear();
    DeviceGrant bad = g;
    bad.peer_id = "abcd";
    bad_peer.grants.push_back(bad);
    EXPECT_FALSE(fresh.import_snapshot(bad_peer));

    // 能力越界
    Snapshot bad_cap = dup;
    bad_cap.grants.clear();
    DeviceGrant cap = g;
    cap.capability = static_cast<DeviceCapability>(99);
    bad_cap.grants.push_back(cap);
    EXPECT_FALSE(fresh.import_snapshot(bad_cap));

    // 负版本 / 版本 0 带授权
    Snapshot neg = dup;
    neg.grants.clear();
    neg.version = -1;
    EXPECT_FALSE(fresh.import_snapshot(neg));
    Snapshot no_version = dup;
    no_version.version = 0;
    EXPECT_FALSE(fresh.import_snapshot(no_version));
}

TEST_F(DevicePermissionTest, ImportStaleSnapshotIgnored)
{
    // 两个 v1 副本：本地（bob）与对端（carol）各自推进
    DevicePermissionStore local(clock());
    local.grant(bob_, DeviceCapability::kSync, alice_);
    DevicePermissionStore peer(clock());
    peer.grant(carol_, DeviceCapability::kFileTransfer, alice_);

    // 同版本快照：幂等忽略，本地状态不被覆盖
    const Snapshot stale = peer.snapshot();
    EXPECT_EQ(1, stale.version);
    EXPECT_FALSE(local.import_snapshot(stale));
    EXPECT_TRUE(local.check(bob_, DeviceCapability::kSync));
    EXPECT_FALSE(local.check(carol_, DeviceCapability::kFileTransfer));

    // 对端推进到 v3（撤 carol、授 bob 浏览权），新快照整表替换
    peer.revoke(carol_, DeviceCapability::kFileTransfer, alice_);
    peer.grant(bob_, DeviceCapability::kStorageBrowse, alice_);
    const Snapshot newer = peer.snapshot();
    EXPECT_EQ(3, newer.version);
    ASSERT_EQ(1u, newer.grants.size());
    EXPECT_TRUE(local.import_snapshot(newer));
    EXPECT_FALSE(local.check(bob_, DeviceCapability::kSync));
    EXPECT_TRUE(local.check(bob_, DeviceCapability::kStorageBrowse));
}

TEST_F(DevicePermissionTest, ImportEmptySnapshotAtHigherVersionDropsAll)
{
    // 全撤销后的空表是活状态（版本高、无授权），必须能覆盖旧表
    DevicePermissionStore perms(clock());
    perms.grant(bob_, DeviceCapability::kSync, alice_);
    perms.revoke(bob_, DeviceCapability::kSync, alice_);
    const auto snap = perms.snapshot();
    EXPECT_EQ(2, snap.version);
    EXPECT_TRUE(snap.grants.empty());

    DevicePermissionStore fresh(clock());
    fresh.grant(carol_, DeviceCapability::kSync, alice_);
    EXPECT_TRUE(fresh.import_snapshot(snap));
    EXPECT_FALSE(fresh.check(carol_, DeviceCapability::kSync));
}

} // namespace
} // namespace falcon::net
