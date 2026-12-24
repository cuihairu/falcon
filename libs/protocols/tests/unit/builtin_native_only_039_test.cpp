/**
 * @file builtin_native_only_039_test.cpp
 * @brief DLC-039 final acceptance: builtin handlers use native sessions only via engine, no shadow tasks, one terminal
 */

#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/protocols/builtin_handlers.hpp>
#include "scripted_http_server.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using falcon::DownloadEngine;
using falcon::DownloadOptions;
using falcon::TaskStatus;

class TransitionLog final : public falcon::IEventListener {
public:
    void on_status_changed(falcon::TaskId, TaskStatus from, TaskStatus to) override {
        std::lock_guard<std::mutex> lock(mutex_);
        transitions.emplace_back(from, to);
    }

    int terminal_count() const {
        std::lock_guard<std::mutex> lock(mutex_);
        int n = 0;
        for (const auto& [from, to] : transitions) {
            if (to == TaskStatus::Completed || to == TaskStatus::Failed ||
                to == TaskStatus::Cancelled) {
                ++n;
            }
        }
        return n;
    }

    TaskStatus last_status() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return transitions.empty() ? TaskStatus::Pending : transitions.back().second;
    }

private:
    mutable std::mutex mutex_;
    std::vector<std::pair<TaskStatus, TaskStatus>> transitions;
};

std::string b64(const std::string& in) {
    static constexpr char tbl[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    size_t i = 0;
    for (; i + 3 <= in.size(); i += 3) {
        const unsigned a = static_cast<unsigned char>(in[i]);
        const unsigned b = static_cast<unsigned char>(in[i + 1]);
        const unsigned c = static_cast<unsigned char>(in[i + 2]);
        out += tbl[a >> 2];
        out += tbl[((a & 3) << 4) | (b >> 4)];
        out += tbl[((b & 15) << 2) | (c >> 6)];
        out += tbl[c & 63];
    }
    const size_t rem = in.size() - i;
    if (rem == 1) {
        const unsigned a = static_cast<unsigned char>(in[i]);
        out += tbl[a >> 2];
        out += tbl[(a & 3) << 4];
        out += "==";
    } else if (rem == 2) {
        const unsigned a = static_cast<unsigned char>(in[i]);
        const unsigned b = static_cast<unsigned char>(in[i + 1]);
        out += tbl[a >> 2];
        out += tbl[((a & 3) << 4) | (b >> 4)];
        out += tbl[(b & 15) << 2];
        out += '=';
    }
    return out;
}

std::string read_all(const std::string& p) {
    std::ifstream f(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(f)), {});
}

void expect_single_terminal_download(const std::string& url,
                                     const std::string& expect_path_fragment,
                                     falcon::testscripts::ScriptedHttpServer& server,
                                     const std::string& tag) {
    SCOPED_TRACE(tag);
    DownloadEngine engine;
    engine.register_builtin_handlers(falcon::register_builtin_protocol_handlers);

    const auto dir = std::filesystem::temp_directory_path() /
                     ("falcon-039-" + tag + "-" +
                      std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(dir);
    const std::string out = (dir / "out.bin").string();

    DownloadOptions options;
    options.max_connections = 1;
    options.resume_enabled = false;
    options.output_directory = dir.string();
    options.output_filename = "out.bin";

    TransitionLog log;
    auto task = engine.add_task(url, options);
    ASSERT_NE(task, nullptr);
    task->set_output_path(out);
    task->set_listener(&log);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    EXPECT_EQ(task->status(), TaskStatus::Completed) << task->error_message();
    EXPECT_EQ(log.terminal_count(), 1) << "expected exactly one terminal transition";
    EXPECT_EQ(log.last_status(), TaskStatus::Completed);
    EXPECT_EQ(read_all(out), "native-only-039-body\n");

    if (!expect_path_fragment.empty()) {
        EXPECT_GE(server.count_requests(expect_path_fragment, "GET"), 1u);
    }

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

} // namespace

TEST(BuiltInNativeOnly039Test, PlainHttpCompletesOnceThroughNativeSession) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse r;
    r.body = "native-only-039-body\n";
    server.set_response("/plain039.bin", r);
    expect_single_terminal_download(server.url("/plain039.bin"), "/plain039.bin",
                                    server, "http");
    server.stop();
}

TEST(BuiltInNativeOnly039Test, ThunderWrapperCompletesOnceWithoutShadowTask) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse r;
    r.body = "native-only-039-body\n";
    server.set_response("/thunder039.bin", r);
    const std::string wrapped =
        "thunder://" + b64("AA" + server.url("/thunder039.bin") + "ZZ");
    expect_single_terminal_download(wrapped, "/thunder039.bin", server, "thunder");
    server.stop();
}

TEST(BuiltInNativeOnly039Test, QQDLWrapperCompletesOnceWithoutShadowTask) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse r;
    r.body = "native-only-039-body\n";
    server.set_response("/qqdl039.bin", r);
    const std::string wrapped = "qqdl://" + b64(server.url("/qqdl039.bin"));
    expect_single_terminal_download(wrapped, "/qqdl039.bin", server, "qqdl");
    server.stop();
}

TEST(BuiltInNativeOnly039Test, FlashGetWrapperCompletesOnceWithoutShadowTask) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse r;
    r.body = "native-only-039-body\n";
    server.set_response("/fg039.bin", r);
    const std::string wrapped =
        "flashget://" + b64("[FLASHGET]" + server.url("/fg039.bin") + "[FLASHGET]");
    expect_single_terminal_download(wrapped, "/fg039.bin", server, "flashget");
    server.stop();
}

TEST(BuiltInNativeOnly039Test, MetalinkCompletesOnceThroughNativeSession) {
    falcon::testscripts::ScriptedHttpServer server;
    server.start();
    falcon::testscripts::FakeResponse r;
    r.body = "native-only-039-body\n";
    server.set_response("/ml-mirror039.bin", r);

    const std::string xml =
        "<?xml version=\"1.0\"?>"
        "<metalink xmlns=\"urn:ietf:params:xml:ns:metalink\">"
        "<file name=\"ml-out.bin\"><size>21</size>"
        "<url>" + server.url("/ml-mirror039.bin") + "</url>"
        "</file></metalink>";
    server.set_response("/doc039.meta4",
                        falcon::testscripts::FakeResponse{200, "OK", {}, xml, false, {}, false, false, 0, {}});

    expect_single_terminal_download(server.url("/doc039.meta4"), "/ml-mirror039.bin",
                                    server, "metalink");
    server.stop();
}
