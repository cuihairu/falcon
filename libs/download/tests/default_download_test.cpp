#include <falcon/download.hpp>

#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

class TempOutputDirectory {
public:
    TempOutputDirectory() {
        static std::atomic<unsigned> sequence{0};
        path_ = std::filesystem::temp_directory_path() /
            ("falcon_download_default_" +
             std::to_string(sequence.fetch_add(1)) + "_" +
             std::to_string(std::chrono::steady_clock::now()
                                .time_since_epoch().count()));
        std::filesystem::create_directories(path_);
    }
    ~TempOutputDirectory() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    std::string string() const { return path_.string(); }
    std::filesystem::path file(const char* name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

TEST(DownloadFacade, DownloadsHttpWithoutManualHandlerRegistration) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    const std::string body = "download facade local payload";
    falcon::testscripts::FakeResponse response;
    response.body = body;
    server.set_response("/artifact.bin", response);

    TempOutputDirectory output;
    auto engine = falcon::create_download_engine();
    const auto url = server.url("/artifact.bin");
    ASSERT_TRUE(engine->is_url_supported(url));

    falcon::DownloadOptions options;
    options.output_directory = output.string();
    options.output_filename = "artifact.bin";
    options.resume_enabled = false;
    auto task = engine->add_task(url, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine->start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed)
        << task->error_message();

    std::ifstream file(output.file("artifact.bin"), std::ios::binary);
    const std::string actual(std::istreambuf_iterator<char>(file), {});
    EXPECT_EQ(actual, body);
}

} // namespace

namespace {

std::string read_all_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

} // namespace

TEST(DownloadConfiguredFactory106aTest, EngineConfigConcurrencyAndBudgetsApplied) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    const std::string body(1024 * 1024 + 77, 'm');
    falcon::testscripts::FakeResponse resp;
    resp.body = body;
    resp.support_range = true;
    resp.headers.emplace_back("Accept-Ranges", "bytes");
    server.set_response("/cfg.bin", resp);

    falcon::EngineConfig config;
    config.max_concurrent_tasks = 2;
    config.max_active_data_flows = 4;
    config.max_data_flows_per_task = 2;
    config.max_data_flows_per_host = 4;
    config.max_buffered_write_bytes = 256 * 1024;
    config.write_buffer_low_watermark = 128 * 1024;
    config.global_speed_limit = 200 * 1024 * 1024;
    config.global_speed_burst = 1024 * 1024;

    auto engine = falcon::create_download_engine(config);
    EXPECT_EQ(engine->config().max_concurrent_tasks, 2u);
    EXPECT_EQ(engine->config().max_active_data_flows, 4u);
    EXPECT_EQ(engine->config().max_data_flows_per_task, 2u);
    EXPECT_EQ(engine->config().max_buffered_write_bytes, 256u * 1024u);
    EXPECT_EQ(engine->config().write_buffer_low_watermark, 128u * 1024u);
    EXPECT_EQ(engine->config().global_speed_limit, 200u * 1024u * 1024u);

    TempOutputDirectory output;
    // default DownloadOptions creating multiple concurrent tasks verifies engine downloads normally under custom concurrency config
    std::vector<falcon::DownloadTask::Ptr> tasks;
    for (int i = 0; i < 3; ++i) {
        falcon::DownloadOptions options;
        options.output_directory = output.string();
        options.output_filename = "cfg-" + std::to_string(i) + ".bin";
        auto t = engine->add_task(server.url("/cfg.bin"), options);
        ASSERT_NE(t, nullptr);
        ASSERT_TRUE(engine->start_task(t->id()));
        tasks.push_back(t);
    }
    for (const auto& t : tasks) {
        ASSERT_TRUE(t->wait_for(std::chrono::seconds(20)));
        ASSERT_EQ(t->status(), falcon::TaskStatus::Completed) << t->error_message();
    }
    EXPECT_EQ(read_all_file(output.file("cfg-0.bin")), body);
    EXPECT_EQ(read_all_file(output.file("cfg-2.bin")), body);
    server.stop();
}

TEST(DownloadConfiguredFactory106aTest, DefaultFactoryStillDownloadsOffline) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse resp;
    resp.body = "default-factory-offline-ok";
    server.set_response("/def.bin", resp);
    TempOutputDirectory output;
    auto engine = falcon::create_download_engine();
    falcon::DownloadOptions options;
    options.output_directory = output.string();
    options.output_filename = "def.bin";
    auto t = engine->add_task(server.url("/def.bin"), options);
    ASSERT_NE(t, nullptr);
    ASSERT_TRUE(engine->start_task(t->id()));
    ASSERT_TRUE(t->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(t->status(), falcon::TaskStatus::Completed);
    EXPECT_EQ(read_all_file(output.file("def.bin")), std::string("default-factory-offline-ok"));
    server.stop();
}
