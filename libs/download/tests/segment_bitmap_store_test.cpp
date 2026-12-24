/**
 * @file segment_bitmap_store_test.cpp
 * @brief DLC-106c：分片位图存储按引擎注入，同任务编号各自恢复、互不清理
 */

#include <falcon/download.hpp>
#include <falcon/protocols/file_hash.hpp>
#include <falcon/pull/segmented_puller.hpp>
#include <falcon/segment_store.hpp>
#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace {

struct Backend {
    std::mutex m;
    std::map<std::string, std::vector<falcon::SegmentRangeRecord>> rows;
    int clear_calls = 0;
    int load_calls = 0;
};

falcon::SegmentBitmapStore callbacks_for(std::shared_ptr<Backend> b,
                                          bool ignore_clear = false,
                                          std::vector<falcon::SegmentRangeRecord>* history = nullptr) {
    falcon::SegmentBitmapStore cb;
    cb.load_completed = [b](const std::string& key) {
        std::lock_guard<std::mutex> lk(b->m);
        ++b->load_calls;
        auto it = b->rows.find(key);
        return it == b->rows.end() ? std::vector<falcon::SegmentRangeRecord>{} : it->second;
    };
    cb.upsert_completed = [b, history](const std::string& key, const falcon::SegmentRangeRecord& r) {
        std::lock_guard<std::mutex> lk(b->m);
        b->rows[key].push_back(r);
        if (history) history->push_back(r);
        return true;
    };
    cb.clear = [b, ignore_clear](const std::string& key) {
        std::lock_guard<std::mutex> lk(b->m);
        ++b->clear_calls;
        if (!ignore_clear) b->rows.erase(key);
        return true;
    };
    return cb;
}

std::string read_all(const std::string& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

std::uint64_t range_bytes_from_requests(const std::vector<falcon::testscripts::RecordedRequest>& reqs,
                                        const std::string& path, size_t from_idx) {
    std::uint64_t total = 0;
    for (size_t i = from_idx; i < reqs.size(); ++i) {
        const auto& r = reqs[i];
        if (r.path != path || r.method != "GET") continue;
        if (r.range.rfind("bytes=", 0) != 0) continue;
        const auto dash = r.range.find('-');
        if (dash == std::string::npos) continue;
        try {
            const auto a = std::stoull(r.range.substr(6, dash - 6));
            const auto b = std::stoull(r.range.substr(dash + 1));
            if (b >= a) total += (b - a + 1);
        } catch (...) {}
    }
    return total;
}

} // namespace

TEST(SegmentBitmapStore106cTest, SameTaskIdResumesIndependentlyAndOneStoreClearLeavesOtherIntact) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;

    falcon::protocols::set_pull_source_provider(nullptr);
    struct ResetGlobalStore {
        ~ResetGlobalStore() { falcon::protocols::set_pull_segment_store({}); }
    } reset_global;

    ScriptedHttpServer server;
    server.start();
    const std::string body(20 * 1024 * 1024 + 123, 'B');
    const std::string path = "/seg106c.bin";
    FakeResponse resp;
    resp.body = body;
    resp.support_range = true;
    resp.headers.emplace_back("Accept-Ranges", "bytes");
    server.set_response(path, resp);
    const std::string mpath = "/seg106c-mirror.bin";
    server.set_response(mpath, resp);
    const std::string mirror_url = server.url(mpath);

    const std::string sha = falcon::FileHasher::calculate(
        body.data(), body.size(), falcon::HashAlgorithm::SHA256);

    // 步骤 1：跑一次真实分片下载，收集拉取器写入的规范分片行与 checkpoint_key
    auto seed_backend = std::make_shared<Backend>();
    std::vector<falcon::SegmentRangeRecord> history;
    std::string checkpoint_key;
    {
        falcon::EngineConfig scfg;
        scfg.segment_bitmap_store = callbacks_for(seed_backend, /*ignore_clear=*/true, &history);
        scfg.pull_source_provider = [mirror_url](const std::string&) { return std::vector<std::string>{mirror_url}; };
        auto seeder = falcon::create_download_engine(scfg);
        const auto sdir = std::filesystem::temp_directory_path() /
                          ("falcon-106c-seed-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
        std::filesystem::create_directories(sdir);
        falcon::DownloadOptions opt;
        opt.output_directory = sdir.string();
        opt.output_filename = "seed.bin";
        opt.pull_multi_source = true;
        opt.expected_sha256 = sha;
        auto t = seeder->add_task(server.url(path), opt);
        ASSERT_NE(t, nullptr);
        ASSERT_TRUE(seeder->start_task(t->id()));
        ASSERT_TRUE(t->wait_for(std::chrono::seconds(30)));
        ASSERT_EQ(t->status(), falcon::TaskStatus::Completed) << t->error_message();
        // 从 seed_backend 反查 checkpoint_key（map key 即 checkpoint_key）
        for (const auto& [k, v] : seed_backend->rows) {
            if (k.find(":sha256:") != std::string::npos && k.rfind("1:", 0) == 0) {
                checkpoint_key = k;
                break;
            }
        }
        std::error_code ec;
        std::filesystem::remove_all(sdir, ec);
    }
    if (checkpoint_key.empty() && !seed_backend->rows.empty()) {
        checkpoint_key = seed_backend->rows.begin()->first;
    }
    ASSERT_FALSE(checkpoint_key.empty()) << "seeder produced no bitmap rows";

    // 去重排序历史行，取覆盖前缀（不超过总大小 80%）的连续分片行
    std::sort(history.begin(), history.end(), [](const auto& a, const auto& b) { return a.offset < b.offset; });
    std::vector<falcon::SegmentRangeRecord> prefix_rows;
    std::uint64_t prefix_end = 0;
    for (const auto& r : history) {
        if (r.offset != prefix_end) continue;
        if (prefix_end + r.length > static_cast<std::uint64_t>(body.size() * 0.8)) break;
        prefix_rows.push_back(r);
        prefix_end += r.length;
    }
    ASSERT_FALSE(prefix_rows.empty());
    ASSERT_LT(prefix_end, body.size());
    (void)history;

    // 步骤 2：两个引擎配置各自独立的存储实例
    auto backend_a = std::make_shared<Backend>();
    auto backend_b = std::make_shared<Backend>();
    {
        std::lock_guard<std::mutex> la(backend_a->m), lb(backend_b->m);
        backend_a->rows[checkpoint_key] = prefix_rows;
        backend_b->rows[checkpoint_key] = prefix_rows;
    }

    falcon::EngineConfig ca, cb;
    ca.segment_bitmap_store = callbacks_for(backend_a);
    cb.segment_bitmap_store = callbacks_for(backend_b);
    ca.pull_source_provider = [mirror_url](const std::string&) { return std::vector<std::string>{mirror_url}; };
    cb.pull_source_provider = [mirror_url](const std::string&) { return std::vector<std::string>{mirror_url}; };
    auto engine_a = falcon::create_download_engine(ca);
    auto engine_b = falcon::create_download_engine(cb);

    const auto dir_a = std::filesystem::temp_directory_path() /
                       ("falcon-106c-a-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const auto dir_b = std::filesystem::temp_directory_path() /
                       ("falcon-106c-b-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir_a);
    std::filesystem::create_directories(dir_b);

    falcon::DownloadOptions oa, ob;
    oa.output_directory = dir_a.string(); oa.output_filename = "a.bin";
    oa.pull_multi_source = true; oa.expected_sha256 = sha;
    ob.output_directory = dir_b.string(); ob.output_filename = "b.bin";
    ob.pull_multi_source = true; ob.expected_sha256 = sha;

    auto task_a = engine_a->add_task(server.url(path), oa);
    auto task_b = engine_b->add_task(server.url(path), ob);
    ASSERT_NE(task_a, nullptr);
    ASSERT_NE(task_b, nullptr);
    ASSERT_EQ(task_a->id(), task_b->id())
        << "预期两个引擎产生相同任务编号以验证隔离";

    // 预置仅含已完成前缀字节的 .falcon.tmp（段数据与真实 body 前缀逐字节一致）
    const std::string tmp_a = task_a->output_path() + ".falcon.tmp";
    const std::string tmp_b = task_b->output_path() + ".falcon.tmp";
    {
        std::ofstream fa(tmp_a, std::ios::binary | std::ios::trunc);
        fa.write(body.data(), static_cast<std::streamsize>(prefix_end));
        std::ofstream fb(tmp_b, std::ios::binary | std::ios::trunc);
        fb.write(body.data(), static_cast<std::streamsize>(prefix_end));
    }

    // 先跑引擎 A 到完成（完成时它会清理 A 存储里的位图行）
    ASSERT_TRUE(engine_a->start_task(task_a->id()));
    ASSERT_TRUE(task_a->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(task_a->status(), falcon::TaskStatus::Completed) << task_a->error_message();
    ASSERT_EQ(read_all(task_a->output_path()), body);

    {
        std::lock_guard<std::mutex> lk_b(backend_b->m);
        ASSERT_EQ(backend_b->rows.count(checkpoint_key), 1u)
            << "engine A completion wiped engine B's store rows";
        EXPECT_EQ(backend_b->rows[checkpoint_key].size(), prefix_rows.size());
    }
    EXPECT_GT(backend_a->clear_calls, 0);

    // 释放引擎 A 实例（及其存储引用），验证 B 存储仍然完整
    engine_a.reset();

    // 记录 B 恢复前网络请求位置
    const size_t req_before_b = server.requests().size();
    const int b_load_before = backend_b->load_calls;

    ASSERT_TRUE(engine_b->start_task(task_b->id()));
    ASSERT_TRUE(task_b->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(task_b->status(), falcon::TaskStatus::Completed) << task_b->error_message();
    EXPECT_EQ(read_all(task_b->output_path()), body);

    EXPECT_GT(backend_b->load_calls, b_load_before);
    const auto reqs = server.requests();
    const auto fetched_b = range_bytes_from_requests(reqs, path, req_before_b);
    EXPECT_LT(fetched_b, body.size() * 0.55)
        << "engine B did not reuse its bitmap rows (fetched=" << fetched_b
        << ", total=" << body.size() << ", prefix=" << prefix_end << ")";

    server.stop();
    std::error_code ec;
    std::filesystem::remove_all(dir_a, ec);
    std::filesystem::remove_all(dir_b, ec);
}
