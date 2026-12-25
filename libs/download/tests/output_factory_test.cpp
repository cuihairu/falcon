/**
 * @file output_factory_test.cpp
 * @brief DLC-106d: replaceable transfer output through the download SDK
 */

#include <falcon/download.hpp>

#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>

namespace {

class TempOutputDirectory {
public:
    TempOutputDirectory() {
        static std::atomic<unsigned> sequence{0};
        path_ = std::filesystem::temp_directory_path() /
            ("falcon_download_output_" +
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

/// Injected sink that always fails, simulating a broken storage backend.
class FailingOutput final : public falcon::IDownloadOutput {
public:
    void write_at(std::uint64_t, const void*, std::size_t) override {
        throw std::runtime_error("injected output failure");
    }
    void flush_durable() override {}
    [[nodiscard]] falcon::Bytes written_bytes() const override { return 0; }
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

} // namespace

TEST(OutputFactory106d, InjectedFailingOutputFailsTaskWithoutPublishing) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    const std::string body(64 * 1024, 'x');
    falcon::testscripts::FakeResponse response;
    response.body = body;
    server.set_response("/failing.bin", response);

    TempOutputDirectory output;
    falcon::EngineConfig config;
    config.output_factory = [](const std::filesystem::path&)
        -> std::unique_ptr<falcon::IDownloadOutput> {
        return std::make_unique<FailingOutput>();
    };
    auto engine = falcon::create_download_engine(config);

    falcon::DownloadOptions options;
    options.output_directory = output.string();
    options.output_filename = "failing.bin";
    options.resume_enabled = false;
    auto task = engine->add_task(server.url("/failing.bin"), options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine->start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(20)));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Failed)
        << "a failing output must never be reported as completed";
    EXPECT_FALSE(std::filesystem::exists(output.file("failing.bin")))
        << "nothing may be published when the output fails";
}

TEST(OutputFactory106d, DefaultFactoryStillPublishesAndResets) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    const std::string body(32 * 1024, 'y');
    falcon::testscripts::FakeResponse response;
    response.body = body;
    server.set_response("/default.bin", response);

    TempOutputDirectory output;
    // Inject first, then reset to the default factory at runtime.
    auto engine = falcon::create_download_engine();
    engine->set_output_factory({});

    falcon::DownloadOptions options;
    options.output_directory = output.string();
    options.output_filename = "default.bin";
    options.resume_enabled = false;
    auto task = engine->add_task(server.url("/default.bin"), options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine->start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(20)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed)
        << task->error_message();
    EXPECT_EQ(read_file(output.file("default.bin")), body);
}
