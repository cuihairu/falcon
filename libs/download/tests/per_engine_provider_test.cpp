/**
 * @file per_engine_provider_test.cpp
 * @brief DLC-106b: per-engine source provider injection, isolation and private header non-leakage
 */

#include <falcon/download.hpp>
#include <falcon/pull/segmented_puller.hpp>
#include <falcon/protocols/file_hash.hpp>
#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

namespace {

std::string read_file_str(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

std::filesystem::path make_tmp_dir(const std::string& tag) {
    auto p = std::filesystem::temp_directory_path() /
             ("falcon-106b-" + tag + "-" +
              std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(p);
    return p;
}

size_t count_path_prefix(falcon::testscripts::ScriptedHttpServer& server,
                         const std::string& prefix) {
    size_t n = 0;
    for (const auto& r : server.requests()) {
        if (r.path.rfind(prefix, 0) == 0) ++n;
    }
    return n;
}

bool mirror_headers_clean(falcon::testscripts::ScriptedHttpServer& server,
                          const std::string& prefix, std::string& detail) {
    for (const auto& r : server.requests()) {
        if (r.path.rfind(prefix, 0) != 0) continue;
        for (const auto& [k, v] : r.headers) {
            if (k == "cookie" || k == "authorization") {
                detail = "header " + k + " leaked to mirror request " + r.path;
                return false;
            }
            if (v.find("TOPSECRET-106b") != std::string::npos ||
                v.find("priv-cookie") != std::string::npos) {
                detail = "secret header value leaked to mirror " + r.path;
                return false;
            }
        }
    }
    return true;
}

} // namespace

TEST(PullSourcePerEngine106bTest, TwoEnginesUseOwnMirrorsAndDestroyIndependently) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;

    // set global provider pointing to global-mirror to prove engine-level injection is not crossed by global one
    ScriptedHttpServer global_probe;
    const std::string global_mirror = "http://127.0.0.1:1/global-mirror.bin";
    falcon::protocols::set_pull_source_provider([global_mirror](const std::string&) {
        return std::vector<std::string>{global_mirror};
    });
    struct ResetGlobal {
        ~ResetGlobal() { falcon::protocols::set_pull_source_provider(nullptr); }
    } reset_global;

    ScriptedHttpServer server;
    server.start();
    const std::string body(9 * 1024 * 1024 + 123, 's');
    const std::string sha = falcon::FileHasher::calculate(
        body.data(), body.size(), falcon::HashAlgorithm::SHA256);

    for (const char* p : {"/origin106b.bin", "/mirrorA.bin", "/mirrorB.bin"}) {
        FakeResponse r;
        r.body = body;
        r.support_range = true;
        r.headers.emplace_back("Accept-Ranges", "bytes");
        server.set_response(p, r);
    }
    server.set_slow_body("/origin106b.bin", 500, 65536);
    const std::string mirror_a = server.url("/mirrorA.bin");
    const std::string mirror_b = server.url("/mirrorB.bin");

    falcon::EngineConfig cfg_a;
    cfg_a.pull_source_provider = [mirror_a](const std::string&) {
        return std::vector<std::string>{mirror_a};
    };
    falcon::EngineConfig cfg_b;
    cfg_b.pull_source_provider = [mirror_b](const std::string&) {
        return std::vector<std::string>{mirror_b};
    };

    auto run_one = [&](falcon::DownloadEngine& eng, const std::string& fname) {
        falcon::DownloadOptions opt;
        opt.output_directory = std::filesystem::path(fname).parent_path().string();
        opt.output_filename = std::filesystem::path(fname).filename().string();
        opt.pull_multi_source = true;
        opt.expected_sha256 = sha;
        opt.max_connections = 4;
        opt.headers["Authorization"] = "Bearer TOPSECRET-106b";
        opt.headers["Cookie"] = "session=priv-cookie-106b";
        auto task = eng.add_task(server.url("/origin106b.bin"), opt);
        EXPECT_NE(task, nullptr);
        task->set_output_path(fname);
        if (!task) return;
        EXPECT_TRUE(eng.start_task(task->id()));
        EXPECT_TRUE(task->wait_for(std::chrono::seconds(30)));
        EXPECT_EQ(task->status(), falcon::TaskStatus::Completed) << task->error_message();
        EXPECT_EQ(read_file_str(fname), body);
    };

    const auto dir_a = make_tmp_dir("a");
    const auto dir_b = make_tmp_dir("b");

    auto engine_a = falcon::create_download_engine(cfg_a);
    {
        auto engine_b = falcon::create_download_engine(cfg_b);
        run_one(*engine_a, (dir_a / "a1.bin").string());
        const size_t a_mirror_after_a = count_path_prefix(server, "/mirrorA.bin");
        EXPECT_GT(a_mirror_after_a, 0u) << "engine A never contacted its own mirror";
        EXPECT_EQ(count_path_prefix(server, "/mirrorB.bin"), 0u)
            << "engine A leaked to engine B mirror";

        run_one(*engine_b, (dir_b / "b1.bin").string());
        EXPECT_GT(count_path_prefix(server, "/mirrorB.bin"), 0u);
        EXPECT_EQ(count_path_prefix(server, "/mirrorA.bin"), a_mirror_after_a)
            << "engine B contacted engine A mirror";

        // after destroying engine A, engine B still completes download independently
        engine_a.reset();
        run_one(*engine_b, (dir_b / "b2.bin").string());
    }

    std::string detail;
    EXPECT_TRUE(mirror_headers_clean(server, "/mirrorA.bin", detail)) << detail;
    EXPECT_TRUE(mirror_headers_clean(server, "/mirrorB.bin", detail)) << detail;

    server.stop();
    std::error_code ec;
    std::filesystem::remove_all(dir_a, ec);
    std::filesystem::remove_all(dir_b, ec);
}
