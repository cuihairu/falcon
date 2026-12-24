/**
 * @file metalink_manifest_session_test.cpp
 * @brief DLC-104f：Metalink 清单获取原生会话契约测试
 */

#include "metalink_handler.hpp"

#include <falcon/exceptions.hpp>
#include <falcon/protocol_registry.hpp>
#include <falcon/transfer_session.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::ITransferSessionProvider;
using falcon::ProtocolRegistry;
using falcon::TransferEvent;
using falcon::TransferEventEmitter;
using falcon::TransferEventGate;
using falcon::TransferEventKind;
using falcon::TransferSession;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::protocols::metalink::MetalinkHandler;

constexpr const char* kMirrorBody = "hello falcon metalink\n";
constexpr const char* kMirrorSha256 =
    "1c6e0e149c118ed923131eb8bc659d9bb02842d2a73e74b611740244cf7c252c";

std::string manifest_xml(const std::string& mirror_url) {
    return std::string(
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n"
        "<metalink xmlns=\"http://www.metalinker.org/\">\n"
        "  <files>\n"
        "    <file name=\"payload.bin\">\n"
        "      <size>22</size>\n"
        "      <hashes>\n"
        "        <hash type=\"sha-256\">") + kMirrorSha256 + "</hash>\n"
        "      </hashes>\n"
        "      <resources>\n"
        "        <url type=\"http\" priority=\"1\">" + mirror_url + "</url>\n"
        "      </resources>\n"
        "    </file>\n"
        "  </files>\n"
        "</metalink>\n";
}

class ScriptedProvider final : public falcon::IProtocolHandler,
                               public ITransferSessionProvider {
public:
    std::string scheme = "http";
    std::atomic<int> legacy_download_calls{0};
    std::atomic<int> create_calls{0};
    std::atomic<int> run_calls{0};
    std::function<void(TransferEventEmitter&, const TransferSessionParameters&,
                       const std::function<bool()>&)> body;

    std::string protocol_name() const override { return scheme; }
    std::vector<std::string> supported_schemes() const override { return {scheme}; }
    bool can_handle(const std::string& url) const override {
        return url.rfind(scheme + "://", 0) == 0;
    }
    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo i;
        i.url = url;
        i.total_size = 22;
        return i;
    }
    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {
        ++legacy_download_calls;
    }
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}

    std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& p) override {
        ++create_calls;
        return std::make_unique<Child>(p, *this);
    }

    struct Child final : TransferSession {
        Child(TransferSessionParameters p, ScriptedProvider& o)
            : p_(std::move(p)), o_(o) {}
        const TransferSessionParameters& parameters() const noexcept override { return p_; }
        void run(TransferEventEmitter& events, TransferWriteBarrier&,
                 const std::function<bool()>& cancelled) override {
            ++o_.run_calls;
            if (o_.body) o_.body(events, p_, cancelled);
        }
        TransferSessionParameters p_;
        ScriptedProvider& o_;
    };
};

std::vector<TransferEventKind> run_manifest_session(
    MetalinkHandler& handler, const TransferSessionParameters& params,
    std::string& thrown, const std::function<bool()>& cancelled) {
    auto session = handler.create_session(params);
    std::vector<TransferEventKind> kinds;
    TransferEventGate gate(
        params.task, params.generation,
        [&](const TransferEvent& e) {
            kinds.push_back(e.kind);
            return true;
        });
    TransferEventEmitter emitter(params.task, params.generation, gate);
    TransferWriteBarrier writes;
    try {
        session->run(emitter, writes, cancelled);
    } catch (const std::exception& e) {
        thrown = e.what();
    }
    return kinds;
}

std::filesystem::path temp_out(const std::string& tag) {
    static std::atomic<int> seq{0};
    return std::filesystem::temp_directory_path() /
           ("falcon-104f-" + tag + "-" + std::to_string(seq.fetch_add(1)) + ".bin");
}

} // namespace

TEST(MetalinkManifestSessionTest, ManifestFetchedByChildSessionAndItsCompletedDoesNotFinishParent) {
    ProtocolRegistry registry;
    auto manifest_http = std::make_unique<ScriptedProvider>();
    manifest_http->scheme = "http";
    manifest_http->body = [](TransferEventEmitter& ev, const TransferSessionParameters& p,
                             const std::function<bool()>&) {
        std::ofstream out(p.output_path, std::ios::binary | std::ios::trunc);
        const std::string xml = manifest_xml("https://mirror.test/payload.bin");
        out.write(xml.data(), static_cast<std::streamsize>(xml.size()));
        out.close();
        ev.emit(TransferEventKind::Progress, xml.size(), xml.size());
        ev.emit(TransferEventKind::Completed, xml.size(), xml.size());
    };
    auto* http_raw = manifest_http.get();

    auto mirror_https = std::make_unique<ScriptedProvider>();
    mirror_https->scheme = "https";
    mirror_https->body = [](TransferEventEmitter& ev, const TransferSessionParameters& p,
                            const std::function<bool()>&) {
        std::ofstream out(p.output_path, std::ios::binary | std::ios::trunc);
        out.write(kMirrorBody, static_cast<std::streamsize>(std::char_traits<char>::length(kMirrorBody)));
        out.close();
        ev.emit(TransferEventKind::Completed, 22, 22);
    };

    registry.register_handler(std::move(manifest_http));
    registry.register_handler(std::move(mirror_https));

    MetalinkHandler handler;
    handler.set_protocol_registry(&registry);

    const auto out = temp_out("ok");
    std::error_code ec;
    std::filesystem::remove(out, ec);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"ml-node", 101};
    params.generation = 1;
    params.url = "http://manifest.test/list.meta4";
    params.output_path = out.string();

    std::string thrown;
    const auto kinds = run_manifest_session(handler, params, thrown,
                                            [] { return false; });

    EXPECT_EQ(thrown, "");
    ASSERT_EQ(kinds.size(), 2u) << "parent events count mismatch: " << thrown;
    EXPECT_EQ(kinds[0], TransferEventKind::OutputReady);
    EXPECT_EQ(kinds[1], TransferEventKind::Completed);

    EXPECT_EQ(http_raw->create_calls.load(), 1);
    EXPECT_EQ(http_raw->run_calls.load(), 1);
    EXPECT_EQ(http_raw->legacy_download_calls.load(), 0);

    std::ifstream got(out, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(got)), {});
    EXPECT_EQ(content, std::string(kMirrorBody));
    std::filesystem::remove(out, ec);
}

TEST(MetalinkManifestSessionTest, CancelDuringManifestFetchCreatesNoMirrorSession) {
    ProtocolRegistry registry;
    auto manifest_http = std::make_unique<ScriptedProvider>();
    manifest_http->scheme = "http";
    std::atomic<bool> child_entered{false};
    manifest_http->body = [&](TransferEventEmitter&, const TransferSessionParameters&,
                              const std::function<bool()>& cancelled) {
        child_entered.store(true);
        for (int i = 0; i < 2000; ++i) {
            if (cancelled && cancelled()) return;
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    };
    auto* http_raw = manifest_http.get();

    auto mirror_https = std::make_unique<ScriptedProvider>();
    mirror_https->scheme = "https";
    auto* mirror_raw = mirror_https.get();

    registry.register_handler(std::move(manifest_http));
    registry.register_handler(std::move(mirror_https));

    MetalinkHandler handler;
    handler.set_protocol_registry(&registry);

    TransferSessionParameters params;
    params.task = falcon::TaskKey{"ml-cancel", 202};
    params.generation = 1;
    params.url = "http://manifest.test/cancel.meta4";
    params.output_path = temp_out("cancel").string();

    std::atomic<bool> cancelled{false};
    std::atomic<bool> run_returned{false};
    std::vector<TransferEventKind> kinds;
    std::string thrown;
    std::thread t([&] {
        kinds = run_manifest_session(handler, params, thrown,
                                     [&] { return cancelled.load(); });
        run_returned.store(true);
    });
    for (int i = 0; i < 500 && !child_entered.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    ASSERT_TRUE(child_entered.load());
    cancelled.store(true);
    for (int i = 0; i < 500 && !run_returned.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    t.join();

    ASSERT_TRUE(run_returned.load());
    EXPECT_TRUE(kinds.empty());
    EXPECT_EQ(http_raw->legacy_download_calls.load(), 0);
    EXPECT_EQ(mirror_raw->create_calls.load(), 0);
    EXPECT_EQ(mirror_raw->run_calls.load(), 0);
    EXPECT_EQ(mirror_raw->legacy_download_calls.load(), 0);
}
