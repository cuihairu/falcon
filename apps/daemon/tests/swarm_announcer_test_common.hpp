#pragma once

// Shared test infrastructure for the swarm_announcer_test family (swarm_announcer_test*.cpp):
// record-style FakeGateway, temp-file/timing/polling helpers, FakeRegistry, the hash
// table stub and the SwarmAnnouncerTest fixture. Anonymous-namespace entities here give
// each translation unit its own internal copy.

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

namespace {

namespace fs = std::filesystem;

using falcon::daemon::ISwarmDataRegistry;
using falcon::daemon::P2spConfig;
using falcon::daemon::SwarmAnnounceItem;
using falcon::daemon::SwarmAnnouncer;
using falcon::daemon::SwarmAnnouncerGateway;
using falcon::daemon::SwarmAnnouncerTiming;
using falcon::daemon::SwarmHashFn;
using falcon::daemon::SwarmTaskInfoFn;

// ---------------------------------------------------------------------------
// 测试基建
// ---------------------------------------------------------------------------

constexpr std::size_t kFileSize = 1024;
const std::string kHashA(64, 'a');
const std::string kHashB(64, 'b');

/// 记录型网关：announce/retract 调用全量留痕（条目快照 + 结果序列），
/// 会话串与失败注入可由测试线程驱动。方法可在任意线程调用。
class FakeGateway : public SwarmAnnouncerGateway {
public:
    bool start(std::string* error) override {
        std::lock_guard<std::mutex> lock(mu_);
        ++start_calls_;
        if (!start_ok_) {
            if (error != nullptr) *error = "fake gateway start failure";
            return false;
        }
        return true;
    }

    void stop() override {
        std::lock_guard<std::mutex> lock(mu_);
        ++stop_calls_;
    }

    std::string session() override {
        std::lock_guard<std::mutex> lock(mu_);
        return session_;
    }

    std::string node_id() override {
        std::lock_guard<std::mutex> lock(mu_);
        return node_id_;
    }

    bool announce(const std::vector<SwarmAnnounceItem>& items) override {
        std::lock_guard<std::mutex> lock(mu_);
        announce_calls_.push_back(items);
        const bool ok = fail_next_announces_ <= 0;
        announce_results_.push_back(ok);
        if (fail_next_announces_ > 0) --fail_next_announces_;
        return ok;
    }

    bool retract(const std::vector<std::string>& sha256s) override {
        std::lock_guard<std::mutex> lock(mu_);
        retract_calls_.push_back(sha256s);
        const bool ok = fail_next_retracts_ <= 0;
        if (fail_next_retracts_ > 0) --fail_next_retracts_;
        return ok;
    }

    // ---- 测试线程观测 / 驱动 ----
    std::size_t announce_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return announce_calls_.size();
    }

    std::vector<std::vector<SwarmAnnounceItem>> announce_calls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return announce_calls_;
    }

    std::vector<bool> announce_results() const {
        std::lock_guard<std::mutex> lock(mu_);
        return announce_results_;
    }

    std::size_t retract_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return retract_calls_.size();
    }

    std::vector<std::vector<std::string>> retract_calls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return retract_calls_;
    }

    int stop_calls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return stop_calls_;
    }

    void set_session(const std::string& session) {
        std::lock_guard<std::mutex> lock(mu_);
        session_ = session;
    }

    void set_node_id(const std::string& node_id) {
        std::lock_guard<std::mutex> lock(mu_);
        node_id_ = node_id;
    }

    void set_start_ok(bool ok) {
        std::lock_guard<std::mutex> lock(mu_);
        start_ok_ = ok;
    }

    void fail_next_announces(int count) {
        std::lock_guard<std::mutex> lock(mu_);
        fail_next_announces_ = count;
    }

    void fail_next_retracts(int count) {
        std::lock_guard<std::mutex> lock(mu_);
        fail_next_retracts_ = count;
    }

private:
    mutable std::mutex mu_;
    std::vector<std::vector<SwarmAnnounceItem>> announce_calls_;
    std::vector<bool> announce_results_;
    std::vector<std::vector<std::string>> retract_calls_;
    std::string session_ = "s-1";
    std::string node_id_ = "0123456789abcdef0123456789abcdef";
    bool start_ok_ = true;
    int fail_next_announces_ = 0;
    int fail_next_retracts_ = 0;
    int start_calls_ = 0;
    int stop_calls_ = 0;
};

/// 任务信息表：task_id → (url, p2sp_share)。仅测试线程访问
///（on_completed 在测试线程同步查询）。
using TaskInfoMap = std::map<falcon::TaskId, std::pair<std::string, std::string>>;

SwarmTaskInfoFn task_info_from(TaskInfoMap& map) {
    return [&map](falcon::TaskId id, std::string& url, std::string& share_flag) {
        const auto it = map.find(id);
        if (it == map.end()) return false;
        url = it->second.first;
        share_flag = it->second.second;
        return true;
    };
}

/// 哈希表：path → sha256；未登记路径返回空串（= 哈希失败）。
struct HashTable {
    std::mutex mu;
    std::map<std::string, std::string> by_path;

    void set(const std::string& path, const std::string& hash) {
        std::lock_guard<std::mutex> lock(mu);
        by_path[path] = hash;
    }

    void erase(const std::string& path) {
        std::lock_guard<std::mutex> lock(mu);
        by_path.erase(path);
    }

    SwarmHashFn fn() {
        return [this](const std::string& path) -> std::string {
            std::lock_guard<std::mutex> lock(mu);
            const auto it = by_path.find(path);
            return it == by_path.end() ? std::string{} : it->second;
        };
    }
};

/// 写临时文件（gtest_discover_tests 每用例独立进程，固定名安全）
std::string write_temp_file(const std::string& name, const std::string& content) {
    const std::string path = ::testing::TempDir() + name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
    return path;
}

/// 快时序：poll 10ms；续租上限 60s（不续租，需要续租节拍的用例显式改小）；
/// 退避 10ms 起步、50ms 封顶（jitter 0..12ms）。
SwarmAnnouncerTiming fast_timing() {
    SwarmAnnouncerTiming timing;
    timing.poll_interval = std::chrono::milliseconds(10);
    timing.renewal_cap = std::chrono::seconds(60);
    timing.backoff_base = std::chrono::milliseconds(10);
    timing.backoff_cap = std::chrono::milliseconds(50);
    return timing;
}

template <typename Pred>
bool wait_for(Pred pred, std::chrono::milliseconds budget = std::chrono::seconds(2)) {
    const auto deadline = std::chrono::steady_clock::now() + budget;
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    return pred();
}

const SwarmAnnounceItem* find_item(const std::vector<SwarmAnnounceItem>& items,
                                   bool is_file) {
    for (const auto& item : items) {
        if (item.is_file == is_file) return &item;
    }
    return nullptr;
}

/// 两次公告逐字段一致（补差 = 同内容全量重公告；SwarmAnnounceItem 无 ==）
void expect_same_items(const std::vector<SwarmAnnounceItem>& lhs,
                       const std::vector<SwarmAnnounceItem>& rhs) {
    ASSERT_EQ(lhs.size(), rhs.size());
    for (std::size_t i = 0; i < lhs.size(); ++i) {
        EXPECT_EQ(lhs[i].is_file, rhs[i].is_file);
        EXPECT_EQ(lhs[i].sha256, rhs[i].sha256);
        EXPECT_EQ(lhs[i].name, rhs[i].name);
        EXPECT_EQ(lhs[i].has_size, rhs[i].has_size);
        EXPECT_EQ(lhs[i].size, rhs[i].size);
        EXPECT_EQ(lhs[i].url, rhs[i].url);
        EXPECT_EQ(lhs[i].ttl_s, rhs[i].ttl_s);
    }
}

// ---------------------------------------------------------------------------
/// ISwarmDataRegistry 记录型 fake：调用留痕 + 按调用序演进的净态快照。
/// 台账操作与网关调用同在 announcer 工作线程串行执行——观测到某次
/// 网关调用即可断言先行的台账操作已发生（顺序性断言的观测支点）。
class FakeRegistry : public ISwarmDataRegistry {
public:
    void register_resource(const std::string& sha256_hex,
                           const std::string& path) override {
        std::lock_guard<std::mutex> lock(mu_);
        registers_.emplace_back(sha256_hex, path);
        state_[sha256_hex] = path;
    }

    void unregister_resource(const std::string& sha256_hex) override {
        std::lock_guard<std::mutex> lock(mu_);
        unregisters_.push_back(sha256_hex);
        state_.erase(sha256_hex);
    }

    void clear() override {
        std::lock_guard<std::mutex> lock(mu_);
        ++clear_calls_;
        state_.clear();
    }

    std::vector<std::pair<std::string, std::string>> register_calls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return registers_;
    }

    std::size_t register_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return registers_.size();
    }

    std::vector<std::string> unregister_calls() const {
        std::lock_guard<std::mutex> lock(mu_);
        return unregisters_;
    }

    std::size_t unregister_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return unregisters_.size();
    }

    int clear_count() const {
        std::lock_guard<std::mutex> lock(mu_);
        return clear_calls_;
    }

    std::map<std::string, std::string> state() const {
        std::lock_guard<std::mutex> lock(mu_);
        return state_;
    }

private:
    mutable std::mutex mu_;
    std::vector<std::pair<std::string, std::string>> registers_;
    std::vector<std::string> unregisters_;
    int clear_calls_ = 0;
    std::map<std::string, std::string> state_;
};

// ---------------------------------------------------------------------------
// 用例
// ---------------------------------------------------------------------------

} // namespace

class SwarmAnnouncerTest : public ::testing::Test {
protected:
    void SetUp() override {
        gateway_ = std::make_unique<FakeGateway>();
        gw_ = gateway_.get();
    }

    /// 以当前 config/timing/tasks/hashes 组装并启动 announcer
    bool start_announcer(std::string* error = nullptr) {
        announcer_ = std::make_unique<SwarmAnnouncer>(
            config_, std::move(gateway_), task_info_from(tasks_), hashes_.fn(),
            timing_, &registry_);
        return announcer_->start(error);
    }

    void TearDown() override { announcer_.reset(); }

    TaskInfoMap tasks_;
    HashTable hashes_;
    std::unique_ptr<FakeGateway> gateway_;
    FakeGateway* gw_ = nullptr;
    P2spConfig config_;
    SwarmAnnouncerTiming timing_ = fast_timing();
    FakeRegistry registry_;
    std::unique_ptr<SwarmAnnouncer> announcer_;
};

namespace {


} // namespace
