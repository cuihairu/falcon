#include "json_rpc_server_coverage_test_common.hpp"

#include "scripted_http_server.hpp"

#include <falcon/file_hash.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/pull/segmented_puller.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

using falcon::testscripts::FakeResponse;
using falcon::testscripts::ScriptedHttpServer;

std::string read_binary_file(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(input),
                       std::istreambuf_iterator<char>());
}

TEST_F(JsonRpcCoverageTest, RpcCreatedHttpTaskUsesP2spSourcesAndVerifiesDigest) {
    engine_.register_builtin_handlers(falcon::register_builtin_protocol_handlers);

    ScriptedHttpServer http;
    http.start();
    FakeResponse response;
    response.body = "rpc-created-p2sp-http-transfer";
    response.support_range = true;
    response.headers.emplace_back("Accept-Ranges", "bytes");
    http.set_response("/origin", response);
    http.set_response("/mirror", response);
    const auto digest = falcon::FileHasher::calculate(
        response.body.data(), response.body.size(),
        falcon::HashAlgorithm::SHA256);
    std::size_t provider_calls = 0;
    std::string discovered_digest;
    falcon::protocols::set_pull_source_provider(
        [&http, &provider_calls, &discovered_digest](const std::string& value) {
            ++provider_calls;
            discovered_digest = value;
            return std::vector<std::string>{http.url("/mirror")};
        });
    struct ProviderReset {
        ~ProviderReset() {
            falcon::protocols::set_pull_source_provider(nullptr);
        }
    } reset_provider;

    start_server();
    const auto run_id = std::chrono::steady_clock::now().time_since_epoch().count();
    const std::filesystem::path output_dir =
        std::filesystem::path(::testing::TempDir()) /
        ("rpc-p2sp-" + std::to_string(run_id));
    std::filesystem::create_directories(output_dir);
    const auto output_path = output_dir / "rpc-p2sp.bin";
    const json options = {
        {"dir", output_dir.string()},
        {"out", output_path.filename().string()},
        {"pull-multi-source", true},
        {"expected-sha256", digest},
        {"max-connection-per-server", 2},
    };
    auto created = call("falcon.task.create",
        json::array({json::array({http.url("/origin")}), options}));
    ASSERT_TRUE(created.contains("result")) << created.dump();
    const auto gid = created["result"].get<std::string>();
    const auto id = static_cast<falcon::TaskId>(std::stoull(gid, nullptr, 16));
    auto task = engine_.get_task(id);
    ASSERT_TRUE(task);
    ASSERT_TRUE(task->wait_for(std::chrono::seconds{10}));
    engine_.wait_all();

    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed)
        << task->error_message();
    EXPECT_TRUE(task->options().pull_multi_source);
    EXPECT_EQ(task->options().expected_sha256, digest);
    EXPECT_EQ(discovered_digest, digest);
    EXPECT_EQ(provider_calls, 1U);
    EXPECT_GE(http.count_requests("/origin", "GET"), 1U);
    EXPECT_GE(http.count_requests("/mirror", "GET"), 1U);
    EXPECT_EQ(read_binary_file(output_path), response.body);
    ASSERT_TRUE(task->get_verification().has_value());
    EXPECT_EQ(task->get_verification()->status,
              falcon::VerificationStatus::Passed);
}

}  // namespace
