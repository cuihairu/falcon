
// P2SP 公告组件测试（docs/developer/p2sp-network.md §16.4 SwarmAnnouncer +
// §16.6 时序注入）。swarm_announcer.cpp 以 #else 分支（无 FALCON_HAS_SWARM）
// 编入本目标：真实网关经 SwarmAnnouncerGateway 接缝替换为记录型 fake，
// 时序用短间隔（poll 10ms）替代虚拟时钟。
//
// 断言形态纪律：
// - 正向等待用 wait_for（2s 预算，2ms 步进）；
// - 负向断言（「不该发生」）在实现正确时不可能变红——若实现有缺陷，
//   缺陷路径会在远小于观测窗口的时间内确定性触发（恒红），无抖动方向。

#include "daemon/swarm_announcer.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <ios>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "swarm_announcer_test_common.hpp"

namespace {

//==============================================================================
// 公告内容（§16.4 公告形状 + §16.1 隐私过滤）
//==============================================================================

TEST_F(SwarmAnnouncerTest, StandardModeAnnouncesFileAndMirror) {
    tasks_[1] = {"http://mirror.example/files/video.bin", "true"};
    const std::string path =
        write_temp_file("falcon-ann-standard.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 1u);
    const auto& items = calls.front();
    ASSERT_EQ(items.size(), 2u);  // R1 文件 + R2 镜像

    const SwarmAnnounceItem* file_item = find_item(items, true);
    const SwarmAnnounceItem* mirror = find_item(items, false);
    ASSERT_NE(file_item, nullptr);
    ASSERT_NE(mirror, nullptr);

    EXPECT_TRUE(file_item->is_file);
    EXPECT_EQ(file_item->sha256, kHashA);
    EXPECT_EQ(file_item->name, "falcon-ann-standard.bin");
    EXPECT_TRUE(file_item->has_size);
    EXPECT_EQ(file_item->size, kFileSize);
    EXPECT_TRUE(file_item->url.empty());
    // TTL 按配置原样上送（钳制在服务器侧）
    EXPECT_EQ(file_item->ttl_s, std::chrono::seconds(86400));

    EXPECT_FALSE(mirror->is_file);
    EXPECT_EQ(mirror->sha256, kHashA);
    EXPECT_EQ(mirror->url, "http://mirror.example/files/video.bin");
    EXPECT_FALSE(mirror->has_size);
    EXPECT_EQ(mirror->ttl_s, std::chrono::seconds(86400));

    EXPECT_EQ(announcer_->active_count(), 1u);
    EXPECT_TRUE(gw_->retract_calls().empty());
}

TEST_F(SwarmAnnouncerTest, HashOnlyModeOmitsNameAndSize) {
    tasks_[1] = {"", ""};  // 镜像关闭时 URL 不参与公告
    const std::string path =
        write_temp_file("falcon-ann-hashonly.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;
    config_.share.mode = "hash_only";
    config_.share.announce_mirrors = false;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 1u);
    const auto& items = calls.front();
    ASSERT_EQ(items.size(), 1u);
    EXPECT_TRUE(items.front().is_file);
    EXPECT_EQ(items.front().sha256, kHashA);
    // hash_only：资源名与尺寸不上送（防文件名关联）
    EXPECT_TRUE(items.front().name.empty());
    EXPECT_FALSE(items.front().has_size);
    EXPECT_EQ(items.front().size, 0u);
}

TEST_F(SwarmAnnouncerTest, TaskOptOutSkipsAnnouncement) {
    tasks_[1] = {"http://m.example/f.bin", "false"};  // 该任务关闭共享
    const std::string path =
        write_temp_file("falcon-ann-optout.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    // 实现正确时无任何动作；缺陷实现会在远小于窗口内入队/公告
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(gw_->announce_count(), 0u);
    EXPECT_EQ(announcer_->queue_depth(), 0u);
    EXPECT_EQ(announcer_->active_count(), 0u);
}

TEST_F(SwarmAnnouncerTest, MagnetUrlSkippedCaseInsensitive) {
    tasks_[1] = {"MAGNET:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567", ""};
    const std::string path =
        write_temp_file("falcon-ann-magnet.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    // 大写前缀同样被过滤（iequals_prefix）
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    EXPECT_EQ(gw_->announce_count(), 0u);
    EXPECT_EQ(announcer_->queue_depth(), 0u);
    EXPECT_EQ(announcer_->active_count(), 0u);
}

TEST_F(SwarmAnnouncerTest, MirrorUrlWithQueryDropped) {
    tasks_[1] = {"http://m.example/f.bin?token=secret", ""};
    const std::string path =
        write_temp_file("falcon-ann-query.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 1u);
    // 带 query 的 URL 可能含凭据：只公告 R1 文件条目
    ASSERT_EQ(calls.front().size(), 1u);
    EXPECT_TRUE(calls.front().front().is_file);
}

TEST_F(SwarmAnnouncerTest, MirrorUrlWithFragmentDropped) {
    tasks_[1] = {"https://m.example/f.bin#frag", ""};
    const std::string path =
        write_temp_file("falcon-ann-frag.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 1u);
    ASSERT_EQ(calls.front().size(), 1u);
    EXPECT_TRUE(calls.front().front().is_file);
}

TEST_F(SwarmAnnouncerTest, MirrorUrlNonHttpSchemeDropped) {
    tasks_[1] = {"ftp://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-ftp.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 1u);
    // 仅 http/https 镜像可公告
    ASSERT_EQ(calls.front().size(), 1u);
    EXPECT_TRUE(calls.front().front().is_file);
}

TEST_F(SwarmAnnouncerTest, AnnounceMirrorsOffDropsMirror) {
    tasks_[1] = {"http://m.example/f.bin", ""};  // 干净 URL：关闸才可验证
    const std::string path =
        write_temp_file("falcon-ann-nomirror.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;
    config_.share.announce_mirrors = false;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 1u);
    ASSERT_EQ(calls.front().size(), 1u);
    EXPECT_TRUE(calls.front().front().is_file);
}

//==============================================================================
// 队列处理与哈希
//==============================================================================

TEST_F(SwarmAnnouncerTest, HashFailureDropsWithoutRetry) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-hashfail.bin", std::string(kFileSize, 'x'));
    // 不登记哈希 → 注入哈希器返回空串
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->queue_depth() == 0; }));
    // 取出即弃：无重试、无活跃条目
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ(gw_->announce_count(), 0u);
    EXPECT_EQ(announcer_->active_count(), 0u);
}

TEST_F(SwarmAnnouncerTest, HashDelayDefersProcessing) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-delay.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;
    config_.share.hash_delay_s = 1;  // 用例只观测 1s 延迟窗口内不处理

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    EXPECT_EQ(announcer_->queue_depth(), 1u);  // 同步入队
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    EXPECT_EQ(gw_->announce_count(), 0u);      // 未到 ready_at 不处理
    EXPECT_EQ(announcer_->queue_depth(), 1u);  // 队列保留（不丢弃）
    EXPECT_EQ(announcer_->active_count(), 0u);
}

//==============================================================================
// 活跃表状态机（续租 / 消失 / 变化 / 补差 / 退避）
//==============================================================================

TEST_F(SwarmAnnouncerTest, RenewalPeriodReannouncesSameContent) {
    timing_.renewal_cap = std::chrono::milliseconds(60);
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-renew.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 2; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 2u);
    expect_same_items(calls[0], calls[1]);
    // 文件仍在：只续租不 retract
    EXPECT_TRUE(gw_->retract_calls().empty());
}

TEST_F(SwarmAnnouncerTest, FileGoneRetractsAndDropsEntry) {
    timing_.renewal_cap = std::chrono::milliseconds(60);  // 消失检测随续租节拍
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-gone.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    std::error_code ec;
    fs::remove(path, ec);
    ASSERT_FALSE(ec) << ec.message();

    ASSERT_TRUE(wait_for([this] { return gw_->retract_count() >= 1; }));
    const auto retracts = gw_->retract_calls();
    ASSERT_EQ(retracts.size(), 1u);
    EXPECT_EQ(retracts[0], std::vector<std::string>{kHashA});
    // 终态摘除：不再重试
    EXPECT_EQ(announcer_->active_count(), 0u);
}

TEST_F(SwarmAnnouncerTest, FileChangedRehashAnnouncesNewThenRetractsOld) {
    timing_.renewal_cap = std::chrono::milliseconds(60);  // 变化检测随续租节拍
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string name = "falcon-ann-changed.bin";
    const std::string path = write_temp_file(name, std::string(100, 'A'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    // 先改哈希表、后改文件：状态机任何 tick 观测到「新 mtime/尺寸」时，
    // 哈希表必然已是新值——不会落进「同哈希刷新元数据」分支卡死用例
    hashes_.set(path, kHashB);
    write_temp_file(name, std::string(200, 'B'));

    ASSERT_TRUE(wait_for([this] {
        for (const auto& call : gw_->announce_calls()) {
            const SwarmAnnounceItem* file_item = find_item(call, true);
            if (file_item != nullptr && file_item->sha256 == kHashB) return true;
        }
        return false;
    }));
    ASSERT_TRUE(wait_for([this] { return gw_->retract_count() >= 1; }));

    // 换源不重叠：retract 的恒为旧哈希，新哈希绝不 retract
    const auto retracts = gw_->retract_calls();
    for (const auto& call : retracts) {
        EXPECT_EQ(call, std::vector<std::string>{kHashA});
    }
    EXPECT_EQ(announcer_->active_count(), 1u);
}


// 活跃条目内容变化但重哈希失败：不公告、置 announce_ok=false 并进入退避
// 窗口（process_active_entry 的 backoff 分支），条目保留待下次 tick 重试。
TEST_F(SwarmAnnouncerTest, FileChangeRehashFailureBacksOffAndKeepsEntry) {
    timing_.renewal_cap = std::chrono::milliseconds(60);  // 变化检测随续租节拍
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string name = "falcon-ann-rehash-fail.bin";
    const std::string path = write_temp_file(name, std::string(100, 'A'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    // 文件变化 + 哈希器失联（返回空串）→ 退避分支，不公告新内容
    hashes_.erase(path);
    write_temp_file(name, std::string(200, 'B'));
    const std::size_t before = gw_->announce_count();

    // 退避窗口内不产生新公告；条目保留（不摘除）
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_EQ(gw_->announce_count(), before);
    EXPECT_EQ(announcer_->active_count(), 1u);
}


// 文件内容变化但重哈希结果与旧哈希相同：元数据刷新 + 续租
// （process_active_entry 的 hash == entry.sha256 分支），不换绑台账。
TEST_F(SwarmAnnouncerTest, FileChangeSameHashRefreshesAndRenews) {
    timing_.renewal_cap = std::chrono::milliseconds(60);  // 变化检测随续租节拍
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string name = "falcon-ann-samehash.bin";
    const std::string path = write_temp_file(name, std::string(100, 'A'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));
    const std::size_t first_count = gw_->announce_count();
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    // 尺寸变化但哈希表仍返回同一哈希 → 同哈希刷新分支
    write_temp_file(name, std::string(200, 'B'));
    ASSERT_TRUE(wait_for([this, first_count] {
        return gw_->announce_count() > first_count;
    }));
    EXPECT_EQ(announcer_->active_count(), 1u);
    // 同哈希续租不 retract
    EXPECT_TRUE(gw_->retract_calls().empty());
}

TEST_F(SwarmAnnouncerTest, SessionChangeReannouncesSameContent) {
    // renewal_cap 60s：第二次公告只可能来自 session 变化补差
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-session.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    gw_->set_session("s-2");
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 2; }));

    const auto calls = gw_->announce_calls();
    ASSERT_GE(calls.size(), 2u);
    // 补差 = 同内容全量重公告
    expect_same_items(calls[0], calls[1]);
    EXPECT_TRUE(gw_->retract_calls().empty());
}

TEST_F(SwarmAnnouncerTest, AnnounceFailureBacksOffThenSucceeds) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-backoff.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;
    gw_->fail_next_announces(1);  // 首次公告失败

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    // 首败 → 指数退避（base 10ms << 1 = 20ms + jitter）→ 重试成功
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 2; }));

    const auto results = gw_->announce_results();
    ASSERT_GE(results.size(), 2u);
    EXPECT_FALSE(results[0]);
    EXPECT_TRUE(results[1]);
    EXPECT_EQ(announcer_->active_count(), 1u);
    EXPECT_TRUE(gw_->retract_calls().empty());
}

//==============================================================================
// 停机 / 热禁用 / 共享翻关 / 启动失败
//==============================================================================

TEST_F(SwarmAnnouncerTest, StopKeepsAnnouncementsWithoutRetract) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-stop.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    // 停机 ≠ 删文件：不 retract（TTL 上界 7d 自愈），网关随工作线程收尾
    announcer_->stop();
    EXPECT_TRUE(gw_->retract_calls().empty());
    EXPECT_GE(gw_->stop_calls(), 1);

    const auto count = gw_->announce_count();
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    EXPECT_EQ(gw_->announce_count(), count);
}

TEST_F(SwarmAnnouncerTest, DisableRetractsAllAnnouncedHashes) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    tasks_[2] = {"http://m.example/g.bin", ""};
    const std::string path1 =
        write_temp_file("falcon-ann-dis1.bin", std::string(kFileSize, 'x'));
    const std::string path2 =
        write_temp_file("falcon-ann-dis2.bin", std::string(32, 'y'));
    hashes_.set(path1, kHashA);
    hashes_.set(path2, kHashB);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path1);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    // 阻塞至全量 retract 完成后才返回
    announcer_->disable();
    const auto retracts = gw_->retract_calls();
    ASSERT_EQ(retracts.size(), 1u);
    EXPECT_EQ(retracts[0], std::vector<std::string>{kHashA});
    EXPECT_EQ(announcer_->active_count(), 0u);
    EXPECT_GE(gw_->stop_calls(), 1);

    // 关闭后完成事件被拒（accepting 位）
    announcer_->on_completed(2, path2);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ(gw_->announce_count(), 1u);
    EXPECT_EQ(announcer_->queue_depth(), 0u);
}

TEST_F(SwarmAnnouncerTest, ApplyShareOffRetractsAllAndIgnoresNewCompletions) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    tasks_[2] = {"http://m.example/g.bin", ""};
    const std::string path1 =
        write_temp_file("falcon-ann-off1.bin", std::string(kFileSize, 'x'));
    const std::string path2 =
        write_temp_file("falcon-ann-off2.bin", std::string(32, 'y'));
    hashes_.set(path1, kHashA);
    hashes_.set(path2, kHashB);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path1);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    P2spConfig::Share off;
    off.enabled = false;
    announcer_->apply_share(off);

    ASSERT_TRUE(wait_for([this] { return gw_->retract_count() >= 1; }));
    const auto retracts = gw_->retract_calls();
    ASSERT_EQ(retracts.size(), 1u);
    EXPECT_EQ(retracts[0], std::vector<std::string>{kHashA});
    EXPECT_EQ(announcer_->active_count(), 0u);

    // 翻关后完成事件被过滤
    announcer_->on_completed(2, path2);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ(gw_->announce_count(), 1u);
    EXPECT_EQ(announcer_->queue_depth(), 0u);
}

TEST_F(SwarmAnnouncerTest, StartFailurePropagatesGatewayError) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-startfail.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;
    gw_->set_start_ok(false);

    std::string error;
    EXPECT_FALSE(start_announcer(&error));
    EXPECT_NE(error.find("fake gateway start failure"), std::string::npos);

    // 未起工作线程：stop/disable 安全 no-op，后续完成事件被拒
    announcer_->stop();
    announcer_->disable();
    announcer_->on_completed(1, path);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(announcer_->queue_depth(), 0u);
    EXPECT_EQ(gw_->announce_count(), 0u);
}

TEST_F(SwarmAnnouncerTest, StatusSnapshotTracksRuntime) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-status.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    auto snap = announcer_->status();
    EXPECT_TRUE(snap.running);
    EXPECT_TRUE(snap.enabled);
    EXPECT_TRUE(snap.registered);  // fake 会话恒 s-1
    EXPECT_EQ(snap.session, "s-1");
    EXPECT_EQ(snap.node_id, "0123456789abcdef0123456789abcdef");
    EXPECT_EQ(snap.announced_count, 0u);
    EXPECT_EQ(snap.queue_depth, 0u);

    // 会话/指纹经网关现读（fake 翻转即见）
    gw_->set_session("s-2");
    EXPECT_EQ(announcer_->status().session, "s-2");
    gw_->set_node_id("fedcba9876543210fedcba9876543210");
    EXPECT_EQ(announcer_->status().node_id,
              "fedcba9876543210fedcba9876543210");
    gw_->set_session("");
    EXPECT_FALSE(announcer_->status().registered);

    // 完成入队 → 公告成功后 announced_count=1 且队列清空
    gw_->set_session("s-3");
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->status().announced_count == 1; }));
    snap = announcer_->status();
    EXPECT_EQ(snap.announced_count, 1u);
    EXPECT_EQ(snap.queue_depth, 0u);
    EXPECT_TRUE(snap.registered);
}

TEST_F(SwarmAnnouncerTest, SetShareEnabledRuntimeToggle) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    tasks_[2] = {"http://m.example/g.bin", ""};
    const std::string path1 =
        write_temp_file("falcon-ann-tog1.bin", std::string(kFileSize, 'x'));
    const std::string path2 =
        write_temp_file("falcon-ann-tog2.bin", std::string(32, 'y'));
    hashes_.set(path1, kHashA);
    hashes_.set(path2, kHashB);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());

    // 幂等：同值翻开无动作
    announcer_->set_share_enabled(true);
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    EXPECT_EQ(gw_->retract_count(), 0u);

    // 翻关：清活跃表 + 全量 retract（announcer 存活），后续完成被过滤
    announcer_->on_completed(1, path1);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));
    announcer_->set_share_enabled(false);
    ASSERT_TRUE(wait_for([this] { return gw_->retract_count() >= 1; }));
    const auto retracts = gw_->retract_calls();
    ASSERT_EQ(retracts.size(), 1u);
    EXPECT_EQ(retracts[0], std::vector<std::string>{kHashA});
    EXPECT_EQ(announcer_->active_count(), 0u);
    EXPECT_FALSE(announcer_->status().enabled);

    announcer_->on_completed(2, path2);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    EXPECT_EQ(gw_->announce_count(), 1u);
    EXPECT_EQ(announcer_->queue_depth(), 0u);

    // 翻开：新完成事件重新进入（one_way=false 生效位随之翻回）
    announcer_->set_share_enabled(true);
    EXPECT_TRUE(announcer_->status().enabled);
    announcer_->on_completed(2, path2);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() == 2; }));
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));
}

// ---------------------------------------------------------------------------
// 数据服务台账接缝（ISwarmDataRegistry）：注册/摘除/清空与公告状态机联动
// ---------------------------------------------------------------------------

TEST_F(SwarmAnnouncerTest, HashSuccessRegistersBeforeAnnounce) {
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-reg1.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return gw_->announce_count() >= 1; }));

    // 注册先于公告（同一工作线程串行）：观测到公告即台账必已注册
    const auto regs = registry_.register_calls();
    ASSERT_EQ(regs.size(), 1u);
    EXPECT_EQ(regs[0].first, kHashA);
    EXPECT_EQ(regs[0].second, path);
    EXPECT_EQ(registry_.unregister_count(), 0u);
    EXPECT_EQ(registry_.clear_count(), 0);
    const auto state = registry_.state();
    ASSERT_EQ(state.size(), 1u);
    EXPECT_EQ(state.at(kHashA), path);
}

TEST_F(SwarmAnnouncerTest, HashFailureDoesNotRegister) {
    // 哈希失败（路径不在哈希表）→ 不公告也不注册
    const std::string path =
        write_temp_file("falcon-ann-regfail.bin", std::string(kFileSize, 'x'));
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->queue_depth() == 0; }));
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    EXPECT_EQ(gw_->announce_count(), 0u);
    EXPECT_EQ(registry_.register_count(), 0u);
    EXPECT_EQ(registry_.unregister_count(), 0u);
    EXPECT_EQ(registry_.clear_count(), 0);
    EXPECT_EQ(announcer_->active_count(), 0u);
}

TEST_F(SwarmAnnouncerTest, FileGoneUnregistersFromDataRegistry) {
    timing_.renewal_cap = std::chrono::milliseconds(60);  // 消失检测随续租节拍
    tasks_[1] = {"http://m.example/f.bin", ""};
    const std::string path =
        write_temp_file("falcon-ann-reggone.bin", std::string(kFileSize, 'x'));
    hashes_.set(path, kHashA);
    config_.share.enabled = true;

    ASSERT_TRUE(start_announcer());
    announcer_->on_completed(1, path);
    ASSERT_TRUE(wait_for([this] { return announcer_->active_count() == 1; }));

    std::error_code ec;
    fs::remove(path, ec);
    ASSERT_FALSE(ec);

    // 摘除先于 retract（同一工作线程）：观测到 retract 即台账必已摘除
    ASSERT_TRUE(wait_for([this] { return gw_->retract_count() >= 1; }));
    const auto unregs = registry_.unregister_calls();
    ASSERT_EQ(unregs.size(), 1u);
    EXPECT_EQ(unregs[0], kHashA);
    EXPECT_TRUE(registry_.state().empty());
}


} // namespace
