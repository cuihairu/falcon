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
