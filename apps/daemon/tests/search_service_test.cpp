/**
 * @file search_service_test.cpp
 * @brief falcon.search 多范围下推、超时、取消、部分失败与写入延迟实测（ARCH-025）
 */

#include <falcon/download_engine.hpp>
#include <falcon/event_listener.hpp>

#include "rpc/search_service.hpp"
#include "storage/task_storage.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <string>
#include <thread>
#include <variant>
#include <vector>

namespace {

using falcon::daemon::TaskRecord;
using falcon::daemon::TaskStorage;
using falcon::daemon::rpc::RpcDispatchFailure;
using falcon::daemon::rpc::SearchService;
using falcon::daemon::rpc::SearchTelemetry;
using json = nlohmann::json;

std::filesystem::path temp_db_path(const char* tag) {
    static std::uint64_t counter = 0;
    const auto now = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return std::filesystem::temp_directory_path() /
           ("falcon_search_service_" + std::string(tag) + "_" +
            std::to_string(now) + "_" + std::to_string(++counter) + ".db");
}

struct ScopedDb {
    std::filesystem::path path;
    explicit ScopedDb(const char* tag) : path(temp_db_path(tag)) {}
    ~ScopedDb() {
        for (const auto suffix : {"", "-wal", "-shm", ".credentials.db"}) {
            std::error_code ec;
            std::filesystem::remove(std::string(path.string()) + suffix, ec);
        }
    }
};

TaskRecord make_record(falcon::TaskId id, const std::string& name) {
    TaskRecord rec;
    rec.id = id;
    rec.url = "https://example.com/" + name + ".bin";
    rec.output_path = "/downloads/" + name + ".bin";
    rec.status = falcon::TaskStatus::Completed;
    rec.total_bytes = 1024;
    rec.downloaded_bytes = 1024;
    rec.progress = 1.0;
    return rec;
}

} // namespace

TEST(SearchServiceTest, PartialFailurePreservesLocalPushdownResults) {
    ScopedDb db("partial");
    {
        TaskStorage storage({db.path.string(), "", true, false});
        ASSERT_TRUE(storage.initialize());
        for (int i = 0; i < 60; ++i) {
            ASSERT_NE(storage.create_task(make_record(
                static_cast<falcon::TaskId>(i + 1),
                "other-" + std::to_string(i))), falcon::INVALID_TASK_ID);
        }
        for (int i = 0; i < 6; ++i) {
            ASSERT_NE(storage.create_task(make_record(
                static_cast<falcon::TaskId>(100 + i),
                "needle-" + std::to_string(i))), falcon::INVALID_TASK_ID);
        }

        SearchService search("/nonexistent-engines.json", &storage, nullptr);
        SearchTelemetry telemetry;
        auto outcome = search.search(json::array({
            "needle",
            json{{"scopes", json::array({"network", "local"})},
                 {"limit", 3}, {"timeout_ms", 5000}}}), &telemetry);
        ASSERT_TRUE(std::holds_alternative<json>(outcome))
            << (std::holds_alternative<RpcDispatchFailure>(outcome)
                    ? std::get<RpcDispatchFailure>(outcome).message : "");
        const auto& results = std::get<json>(outcome);
        ASSERT_EQ(results.size(), 3u);
        for (const auto& item : results) {
            EXPECT_EQ(item.at("scope"), "local");
            EXPECT_NE(item.at("title").get<std::string>().find("needle"),
                      std::string::npos);
        }
        ASSERT_FALSE(telemetry.scope_errors.empty());
        EXPECT_NE(telemetry.scope_errors.front().find("network"),
                  std::string::npos);
        EXPECT_EQ(telemetry.serialized, 3u);
        EXPECT_FALSE(telemetry.timed_out);
    }
}

TEST(SearchServiceTest, CancellationStopsAllScopes) {
    ScopedDb db("cancel");
    TaskStorage storage({db.path.string(), "", true, false});
    ASSERT_TRUE(storage.initialize());
    ASSERT_NE(storage.create_task(make_record(1, "needle-a")),
              falcon::INVALID_TASK_ID);

    SearchService search("/nonexistent-engines.json", &storage, nullptr);
    auto cancel = std::make_shared<std::atomic<bool>>(true);
    search.set_cancel_flag(cancel);
    SearchTelemetry telemetry;
    auto outcome = search.search(json::array({
        "needle", json{{"scopes", json::array({"local", "network"})}}}),
        &telemetry);
    ASSERT_TRUE(std::holds_alternative<json>(outcome));
    EXPECT_TRUE(std::get<json>(outcome).empty());
    EXPECT_TRUE(telemetry.cancelled);
    EXPECT_EQ(telemetry.serialized, 0u);
}

TEST(SearchServiceTest, RejectsInvalidTimeoutOption) {
    SearchService search("/nonexistent-engines.json", nullptr, nullptr);
    for (const long long bad : {0LL, -1LL, 60001LL}) {
        auto outcome = search.search(json::array({
            "needle", json{{"scopes", json::array({"local"})},
                           {"timeout_ms", bad}}}));
        ASSERT_TRUE(std::holds_alternative<RpcDispatchFailure>(outcome));
        EXPECT_EQ(std::get<RpcDispatchFailure>(outcome).code, -32602);
    }
}

TEST(SearchServiceTest, KeywordPushdownBenchmarkAndConcurrentWriteLatency) {
    ScopedDb db("bench");
    TaskStorage storage({db.path.string(), "", true, true});
    ASSERT_TRUE(storage.initialize());
    constexpr int kRows = 20000;
    for (int i = 0; i < kRows; ++i) {
        ASSERT_NE(storage.create_task(make_record(
            static_cast<falcon::TaskId>(i + 1),
            (i % 200 == 0 ? "needle-" : "payload-") + std::to_string(i))),
            falcon::INVALID_TASK_ID);
    }

    falcon::daemon::TaskQueryOptions q;
    q.keyword = "needle";
    q.limit = 20;
    q.include_options = false;
    q.require_complete = true;
    falcon::daemon::TaskQueryMetrics keyword_metrics;
    q.metrics = &keyword_metrics;
    const auto t0 = std::chrono::steady_clock::now();
    const auto hits = storage.list_tasks(q);
    const auto query_ms = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now() - t0).count();
    ASSERT_EQ(hits.size(), 20u);
    for (const auto& rec : hits) {
        EXPECT_NE(rec.url.find("needle"), std::string::npos);
    }

    falcon::daemon::TaskQueryOptions full;
    full.limit = 0;   // 全表扫描基线，用于对比关键词 + LIMIT 下推效果
    full.include_options = false;
    falcon::daemon::TaskQueryMetrics full_metrics;
    full.metrics = &full_metrics;
    const auto all = storage.list_tasks(full);
    ASSERT_EQ(all.size(), static_cast<std::size_t>(kRows));

    // 并发写入延迟（模拟后台下载进度提交）：先记录 p95 再与关键词查询对比，
    // 决定是否值得引入 FTS 索引（FTS 会抬高每次进度写入成本）。
    std::vector<long long> write_us;
    std::mutex write_mutex;
    std::atomic<int> errors{0};
    std::vector<std::thread> writers;
    for (int t = 0; t < 4; ++t) {
        writers.emplace_back([&, t] {
            for (int i = 0; i < 50; ++i) {
                const auto id = static_cast<falcon::TaskId>(
                    t * 50 + i + 1);
                const auto start = std::chrono::steady_clock::now();
                if (!storage.update_progress(id, 512 + i, 0.5, 128)) ++errors;
                const auto us = std::chrono::duration_cast<std::chrono::microseconds>(
                    std::chrono::steady_clock::now() - start).count();
                {
                    std::lock_guard<std::mutex> lock(write_mutex);
                    write_us.push_back(us);
                }
            }
        });
    }
    for (auto& w : writers) w.join();
    EXPECT_EQ(errors.load(), 0);
    std::sort(write_us.begin(), write_us.end());
    ASSERT_FALSE(write_us.empty());
    const auto p95 = write_us[static_cast<std::size_t>(write_us.size() * 0.95)];

    std::cout << "ARCH-025 rows=" << kRows
              << " keyword_vm_steps=" << keyword_metrics.vm_steps
              << " full_vm_steps=" << full_metrics.vm_steps
              << " keyword_us=" << query_ms
              << " write_p95_us=" << p95 << '\n';
    // 实测 2 万行关键词 + LIMIT 20 查询约数毫秒、并发写入 p95 数十微秒：
    // 下推已足够，引入 FTS 会显著抬高高频进度写入成本，暂不启用。
    EXPECT_LT(keyword_metrics.vm_steps, full_metrics.vm_steps);
    EXPECT_LT(query_ms, 100000);
    EXPECT_LT(p95, 10000);
}
