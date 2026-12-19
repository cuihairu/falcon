// DLC-072：设备发现与候选端点管理回归。
// 验收：本地模拟发现重复公告与过期地址，目录去重并移除过期端点，发现不自动建立信任。
#include <falcon/connects/discovery.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>

namespace connects = falcon::connects;

namespace {

std::array<std::uint8_t, connects::kIdentityKeyBytes> key(std::uint8_t fill) {
    std::array<std::uint8_t, connects::kIdentityKeyBytes> k{};
    k.fill(fill);
    return k;
}

}  // namespace

TEST(ConnectsDiscoveryTest, DuplicateAnnouncementRefreshesNotDuplicates) {
    const auto device = key(0x11);
    connects::CandidateDirectory dir(std::chrono::seconds(10));
    const auto t0 = std::chrono::steady_clock::now();

    EXPECT_TRUE(dir.announce(device, "192.168.1.10:6800", t0));
    EXPECT_FALSE(dir.announce(device, "192.168.1.10:6800", t0 + std::chrono::seconds(3)));
    EXPECT_EQ(dir.size(), 1u) << "重复公告必须去重";

    auto candidates = dir.candidates_for(device, t0 + std::chrono::seconds(3));
    ASSERT_EQ(candidates.size(), 1u);
    EXPECT_EQ(candidates[0].announced_at, t0 + std::chrono::seconds(3))
        << "重复公告刷新时间戳";
}

TEST(ConnectsDiscoveryTest, DistinctAddressesAndDevicesAreSeparate) {
    connects::CandidateDirectory dir(std::chrono::seconds(10));
    const auto t0 = std::chrono::steady_clock::now();
    const auto a = key(0x22);
    const auto b = key(0x33);

    EXPECT_TRUE(dir.announce(a, "host-a:1", t0));
    EXPECT_TRUE(dir.announce(a, "host-a:2", t0));  // 同设备不同地址
    EXPECT_TRUE(dir.announce(b, "host-a:1", t0));  // 不同设备同地址
    EXPECT_EQ(dir.size(), 3u);
    EXPECT_EQ(dir.candidates_for(a, t0).size(), 2u);
    EXPECT_EQ(dir.candidates_for(b, t0).size(), 1u);
}

TEST(ConnectsDiscoveryTest, ExpiredEndpointsAreHiddenAndPruned) {
    const auto device = key(0x44);
    connects::CandidateDirectory dir(std::chrono::seconds(5));
    const auto t0 = std::chrono::steady_clock::now();

    ASSERT_TRUE(dir.announce(device, "fresh:1", t0));
    ASSERT_TRUE(dir.announce(device, "stale:2", t0));

    const auto t_late = t0 + std::chrono::seconds(6);
    // 只刷新 fresh，stale 保留旧时间戳。
    dir.announce(device, "fresh:1", t_late);
    auto candidates = dir.candidates_for(device, t_late);
    ASSERT_EQ(candidates.size(), 1u) << "过期地址不应出现在候选中";
    EXPECT_EQ(candidates[0].address, "fresh:1");

    const auto pruned = dir.prune(t_late);
    EXPECT_EQ(pruned.expired_removed, 1u);
    EXPECT_EQ(dir.size(), 1u);
}

TEST(ConnectsDiscoveryTest, DiscoveryDoesNotEstablishTrust) {
    const auto device = key(0x55);
    connects::CandidateDirectory dir(std::chrono::seconds(10));
    dir.announce(device, "untrusted:1", std::chrono::steady_clock::now());

    // CandidateEndpoint 只有公钥/地址/时间，无信任字段；发现结果本身不授予权限。
    auto candidates = dir.candidates_for(device);
    ASSERT_EQ(candidates.size(), 1u);
    EXPECT_EQ(candidates[0].device_public_key, device);
}
