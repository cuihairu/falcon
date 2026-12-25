/**
 * @file device_registry_test.cpp
 * @brief 设备组注册中心（DDC-011）：成员表副本 + 授权表落盘重启恢复
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "rpc/device_registry_service.hpp"

#include <gtest/gtest.h>

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

namespace falcon::daemon::rpc {
namespace {

using falcon::net::DeviceCapability;
using json = nlohmann::json;

/// 设备码：64 hex 小写，按 tag 程序生成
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

std::atomic<int> g_path_counter{0};

/// 每用例独立台账路径（计数 + 线程 id 散列，跨并发测试进程不撞名）
std::string temp_store_path()
{
    const std::size_t who =
        std::hash<std::thread::id>{}(std::this_thread::get_id());
    const auto path = std::filesystem::temp_directory_path()
                      / ("falcon-device-registry-test-"
                         + std::to_string(who) + "-"
                         + std::to_string(g_path_counter++) + ".json");
    std::error_code ec;
    std::filesystem::remove(path, ec);
    return path.string();
}

/// 注入时钟：固定值即可（重启恢复的逐字段比对含时刻字段）
std::function<std::int64_t()> fixed_clock()
{
    return [] { return 1000; };
}

class DeviceRegistryTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        path_ = temp_store_path();
        alice_ = device_hex(0xA1);
        bob_ = device_hex(0xB2);
        carol_ = device_hex(0xC3);
        dave_ = device_hex(0xD4);
    }

    void TearDown() override
    {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    std::string path_;
    std::string alice_, bob_, carol_, dave_;
};

/* ------------------------------------------------------------------ */
/* 验收主路径：服务重启后成员、权限及变更版本可恢复                        */
/* ------------------------------------------------------------------ */

TEST_F(DeviceRegistryTest, RestartRestoresGroupsAndPermissions)
{
    {
        DeviceRegistryService registry(path_, fixed_clock());
        const auto home = registry.create_group("home", alice_, "Alice");
        EXPECT_EQ(1, home.version);
        falcon::net::GroupMember bob;
        bob.device_id = bob_;
        bob.name = "Bob";
        const auto change = registry.add_member(home.group_id, bob, alice_);
        EXPECT_EQ(2, change.version);
        registry.grant(bob_, DeviceCapability::kSync, alice_);
    }  // 服务「重启」：析构后同路径重建

    DeviceRegistryService restarted(path_, fixed_clock());
    // 成员表副本：组名、版本、成员明细（含 joined_at/added_by）逐字段恢复
    const auto groups = restarted.groups();
    ASSERT_EQ(1u, groups.size());
    EXPECT_EQ("home", groups[0].name);
    EXPECT_EQ(2, groups[0].version);
    ASSERT_EQ(2u, groups[0].members.size());
    EXPECT_EQ(alice_, groups[0].members[0].device_id);
    EXPECT_EQ("Alice", groups[0].members[0].name);
    EXPECT_EQ(1000, groups[0].members[0].joined_at);
    EXPECT_EQ(alice_, groups[0].members[0].added_by);
    EXPECT_EQ(bob_, groups[0].members[1].device_id);
    EXPECT_EQ("Bob", groups[0].members[1].name);
    EXPECT_EQ(alice_, groups[0].members[1].added_by);

    falcon::net::DeviceGroupState snapshot;
    ASSERT_TRUE(restarted.group_snapshot(groups[0].group_id, snapshot));
    EXPECT_EQ(2, snapshot.version);

    // 授权表：条目与授予时刻/发起方恢复，default-deny 门即刻生效
    const auto grants = restarted.grants();
    ASSERT_EQ(1u, grants.size());
    EXPECT_EQ(bob_, grants[0].peer_id);
    EXPECT_EQ(DeviceCapability::kSync, grants[0].capability);
    EXPECT_EQ(1000, grants[0].granted_at);
    EXPECT_EQ(alice_, grants[0].granted_by);
    EXPECT_TRUE(restarted.check_permission(bob_, DeviceCapability::kSync));
    EXPECT_FALSE(restarted.check_permission(carol_, DeviceCapability::kSync));
    EXPECT_FALSE(restarted.check_permission(bob_, DeviceCapability::kFileTransfer));
}

TEST_F(DeviceRegistryTest, RevocationSurvivesRestart)
{
    {
        DeviceRegistryService registry(path_, fixed_clock());
        registry.grant(bob_, DeviceCapability::kSync, alice_);
        registry.revoke(bob_, DeviceCapability::kSync, alice_);
    }
    DeviceRegistryService restarted(path_, fixed_clock());
    EXPECT_FALSE(restarted.check_permission(bob_, DeviceCapability::kSync));
    EXPECT_TRUE(restarted.grants().empty());
    // 变更版本随台账恢复（2 = 授 + 撤）
    std::ifstream in(path_);
    ASSERT_TRUE(in.good());
    const json doc = json::parse(in);
    EXPECT_EQ(2, doc["permissions"]["version"].get<int>());
}

/* ------------------------------------------------------------------ */
/* 损坏/缺失台账：不致命，按空注册中心起步                                */
/* ------------------------------------------------------------------ */

TEST_F(DeviceRegistryTest, CorruptFileStartsFreshAndRecovers)
{
    {
        std::ofstream out(path_, std::ofstream::trunc);
        out << "not json {{{";
    }
    DeviceRegistryService registry(path_, fixed_clock());
    EXPECT_TRUE(registry.groups().empty());
    EXPECT_TRUE(registry.grants().empty());

    // 首次变更即重写台账，后续重启读到合法状态
    registry.create_group("home", alice_, "Alice");
    DeviceRegistryService restarted(path_, fixed_clock());
    ASSERT_EQ(1u, restarted.groups().size());
    EXPECT_EQ("home", restarted.groups()[0].name);
}

TEST_F(DeviceRegistryTest, MissingFileStartsFresh)
{
    DeviceRegistryService registry(path_, fixed_clock());
    EXPECT_TRUE(registry.groups().empty());
    EXPECT_TRUE(registry.grants().empty());

    ASSERT_TRUE(registry.save());
    // 台账形状：version + groups 数组 + permissions 对象
    std::ifstream in(path_);
    ASSERT_TRUE(in.good());
    const json doc = json::parse(in);
    EXPECT_EQ(1, doc["version"].get<int>());
    EXPECT_TRUE(doc["groups"].is_array());
    EXPECT_TRUE(doc["permissions"].is_object());
    EXPECT_EQ(0, doc["permissions"]["version"].get<int>());
}

/* ------------------------------------------------------------------ */
/* 非法条目跳过（导入走 import_snapshot 结构校验）                        */
/* ------------------------------------------------------------------ */

TEST_F(DeviceRegistryTest, MalformedEntriesSkipped)
{
    const std::string bad_group_id = device_hex(0xE5);
    json doc;
    doc["version"] = 1;
    doc["groups"] = json::array();

    // 合法组（home，alice）
    json good;
    good["group_id"] = "home";
    good["name"] = "Home";
    good["version"] = 1;
    json member;
    member["device_id"] = alice_;
    member["name"] = "Alice";
    member["joined_at"] = 1000;
    member["added_by"] = alice_;
    good["members"] = json::array({member});
    doc["groups"].push_back(good);

    // 非法组：缺 group_id；缺 members 数组
    json no_id = good;
    no_id["group_id"] = "";
    doc["groups"].push_back(no_id);
    json no_members = good;
    no_members["group_id"] = bad_group_id;
    no_members.erase("members");
    doc["groups"].push_back(no_members);

    // 授权表：合法一条 + 未知能力串 + 缺 peer_id
    json perms;
    perms["version"] = 1;
    perms["grants"] = json::array();
    json good_grant;
    good_grant["peer_id"] = bob_;
    good_grant["capability"] = "sync";
    good_grant["granted_at"] = 1000;
    good_grant["granted_by"] = alice_;
    perms["grants"].push_back(good_grant);
    json bad_cap = good_grant;
    bad_cap["peer_id"] = carol_;
    bad_cap["capability"] = "teleport";
    perms["grants"].push_back(bad_cap);
    json no_peer = good_grant;
    no_peer.erase("peer_id");
    perms["grants"].push_back(no_peer);
    doc["permissions"] = perms;

    {
        std::ofstream out(path_, std::ofstream::trunc);
        out << doc.dump(2);
    }
    DeviceRegistryService registry(path_, fixed_clock());
    // 只有合法组存活
    const auto groups = registry.groups();
    ASSERT_EQ(1u, groups.size());
    EXPECT_EQ("home", groups[0].group_id);
    // 只有合法授权存活
    const auto grants = registry.grants();
    ASSERT_EQ(1u, grants.size());
    EXPECT_EQ(bob_, grants[0].peer_id);
    EXPECT_TRUE(registry.check_permission(bob_, DeviceCapability::kSync));
    EXPECT_FALSE(registry.check_permission(carol_, DeviceCapability::kSync));
}

/* ------------------------------------------------------------------ */
/* 远端变更入账即落盘（复制态经 DDC-007c 投递后的恢复面）                  */
/* ------------------------------------------------------------------ */

TEST_F(DeviceRegistryTest, RemoteApplyPersistsAppliedOnly)
{
    DeviceRegistryService registry(path_, fixed_clock());
    const auto home = registry.create_group("home", alice_, "Alice");

    falcon::net::GroupChange add_bob;
    add_bob.op = falcon::net::GroupChange::Op::kAdd;
    add_bob.group_id = home.group_id;
    add_bob.version = 2;
    add_bob.member.device_id = bob_;
    add_bob.member.name = "Bob";
    add_bob.actor_id = alice_;
    EXPECT_EQ(falcon::net::ApplyChangeStatus::kApplied,
              registry.apply_group_change(add_bob));
    // 重投幂等：不落盘也无状态变化
    EXPECT_EQ(falcon::net::ApplyChangeStatus::kDuplicate,
              registry.apply_group_change(add_bob));

    falcon::net::PermissionChange grant_carol;
    grant_carol.op = falcon::net::PermissionChange::Op::kGrant;
    grant_carol.peer_id = carol_;
    grant_carol.capability = DeviceCapability::kFileTransfer;
    grant_carol.version = 1;
    grant_carol.actor_id = alice_;
    grant_carol.at = 1000;
    EXPECT_EQ(falcon::net::ApplyPermissionStatus::kApplied,
              registry.apply_permission_change(grant_carol));

    DeviceRegistryService restarted(path_, fixed_clock());
    ASSERT_EQ(1u, restarted.groups().size());
    EXPECT_EQ(2, restarted.groups()[0].version);
    EXPECT_TRUE(restarted.check_permission(carol_, DeviceCapability::kFileTransfer));
}

/* ------------------------------------------------------------------ */
/* DLC-107d：移除设备不能经旧组通道记录重新加入（connects 序号门）        */
/* ------------------------------------------------------------------ */

TEST_F(DeviceRegistryTest, RemovedDeviceCannotRejoinViaOldChannelRecord)
{
    DeviceRegistryService registry(path_, fixed_clock());
    const auto home = registry.create_group("home", alice_, "Alice");
    falcon::net::GroupMember bob;
    bob.device_id = bob_;
    bob.name = "Bob";
    const auto add_bob = registry.add_member(home.group_id, bob, alice_);
    registry.remove_member(home.group_id, bob_, alice_);
    falcon::net::DeviceGroupState after;
    ASSERT_TRUE(registry.group_snapshot(home.group_id, after));
    ASSERT_EQ(1u, after.members.size());

    // Replaying the original add record (old version) is rejected.
    falcon::net::GroupChange replay = add_bob;
    EXPECT_EQ(falcon::net::ApplyChangeStatus::kDuplicate,
              registry.apply_group_change(replay));
    ASSERT_TRUE(registry.group_snapshot(home.group_id, after));
    EXPECT_EQ(1u, after.members.size()) << "removed device must not rejoin via replay";

    // A fresh record at the current version re-adds Bob honestly.
    falcon::net::GroupChange readd = add_bob;
    readd.version = after.version + 1;
    EXPECT_EQ(falcon::net::ApplyChangeStatus::kApplied,
              registry.apply_group_change(readd));
    ASSERT_TRUE(registry.group_snapshot(home.group_id, after));
    EXPECT_EQ(2u, after.members.size());

    // 重启恢复：成员表副本落盘恢复
    DeviceRegistryService restarted(path_, fixed_clock());
    ASSERT_EQ(1u, restarted.groups().size());
    EXPECT_EQ(2u, restarted.groups()[0].members.size());
}

/* ------------------------------------------------------------------ */
/* 能力串四门往返                                                        */
/* ------------------------------------------------------------------ */

TEST_F(DeviceRegistryTest, AllCapabilitiesRoundTrip)
{
    {
        DeviceRegistryService registry(path_, fixed_clock());
        registry.grant(bob_, DeviceCapability::kSync, alice_);
        registry.grant(carol_, DeviceCapability::kFileTransfer, alice_);
        registry.grant(dave_, DeviceCapability::kNasTaskManage, alice_);
        registry.grant(device_hex(0xE5), DeviceCapability::kStorageBrowse, alice_);
    }
    DeviceRegistryService restarted(path_, fixed_clock());
    EXPECT_TRUE(restarted.check_permission(bob_, DeviceCapability::kSync));
    EXPECT_TRUE(restarted.check_permission(carol_, DeviceCapability::kFileTransfer));
    EXPECT_TRUE(restarted.check_permission(dave_, DeviceCapability::kNasTaskManage));
    EXPECT_TRUE(restarted.check_permission(device_hex(0xE5),
                                           DeviceCapability::kStorageBrowse));
    // 互不越门
    EXPECT_FALSE(restarted.check_permission(bob_, DeviceCapability::kFileTransfer));
    EXPECT_FALSE(restarted.check_permission(carol_, DeviceCapability::kSync));
}

} // namespace
} // namespace falcon::daemon::rpc
