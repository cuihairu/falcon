// Falcon Protocol Registry Unit Tests

#include <falcon/protocol_registry.hpp>
#include <falcon/exceptions.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace {

class DummyProtocolHandler final : public falcon::IProtocolHandler {
public:
    DummyProtocolHandler(std::string protocol,
                         std::vector<std::string> schemes,
                         std::string url_prefix)
        : protocol_(std::move(protocol))
        , schemes_(std::move(schemes))
        , url_prefix_(std::move(url_prefix)) {}

    [[nodiscard]] std::string protocol_name() const override { return protocol_; }
    [[nodiscard]] std::vector<std::string> supported_schemes() const override { return schemes_; }

    [[nodiscard]] bool can_handle(const std::string& url) const override {
        return !url_prefix_.empty() && url.rfind(url_prefix_, 0) == 0;
    }

    [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                 const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "dummy";
        info.total_size = 0;
        info.supports_resume = false;
        info.content_type = "application/octet-stream";
        return info;
    }

    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}

private:
    std::string protocol_;
    std::vector<std::string> schemes_;
    std::string url_prefix_;
};

} // namespace

TEST(ProtocolRegistryTest, RegisterGet) {
    falcon::ProtocolRegistry manager;

    EXPECT_EQ(manager.handler_count(), 0u);
    EXPECT_EQ(manager.get_handler("foo"), nullptr);

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "foo", std::vector<std::string>{"foo"}, "foo://"));

    EXPECT_EQ(manager.handler_count(), 1u);
    auto* handler = manager.get_handler("foo");
    ASSERT_NE(handler, nullptr);
    EXPECT_FALSE(handler->supports_resume());
    EXPECT_EQ(handler->priority(), 0);
    EXPECT_EQ(manager.supported_protocols(), (std::vector<std::string>{"foo"}));
    EXPECT_EQ(manager.supported_schemes(), (std::vector<std::string>{"foo"}));

    // Note: ProtocolRegistry doesn't provide unload functionality
    // Handlers remain registered for the lifetime of the registry
}

TEST(ProtocolRegistryTest, GetPluginByUrlPrefersHlsForM3u8) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "http"));

    class HlsOnlyHandler final : public falcon::IProtocolHandler {
    public:
        [[nodiscard]] std::string protocol_name() const override { return "hls"; }
        [[nodiscard]] std::vector<std::string> supported_schemes() const override { return {"hls"}; }

        [[nodiscard]] bool can_handle(const std::string& url) const override {
            if (url.rfind("http", 0) != 0) return false;
            return url.find(".m3u8") != std::string::npos || url.find(".mpd") != std::string::npos;
        }

        [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                     const falcon::DownloadOptions&) override {
            falcon::FileInfo info;
            info.url = url;
            info.filename = "playlist";
            info.total_size = 0;
            info.supports_resume = false;
            info.content_type = "application/vnd.apple.mpegurl";
            return info;
        }

        void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
        void pause(falcon::DownloadTask::Ptr) override {}
        void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
        void cancel(falcon::DownloadTask::Ptr) override {}
    };

    manager.register_handler(std::make_unique<HlsOnlyHandler>());

    auto* chosen = manager.get_handler_for_url("https://example.com/stream.m3u8");
    ASSERT_NE(chosen, nullptr);
    EXPECT_EQ(chosen->protocol_name(), "hls");

    auto* normal = manager.get_handler_for_url("https://example.com/index.html");
    ASSERT_NE(normal, nullptr);
    EXPECT_EQ(normal->protocol_name(), "http");
}

TEST(ProtocolRegistryTest, GetPluginByUrlFallsBackToCanHandle) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "custom", std::vector<std::string>{"custom"}, "custom:"));

    auto* chosen = manager.get_handler_for_url("custom:opaque");
    ASSERT_NE(chosen, nullptr);
    EXPECT_EQ(chosen->protocol_name(), "custom");
}

// Added: register multiple plugins
TEST(ProtocolRegistryTest, RegisterMultiplePlugins) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "http"));
    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "ftp", std::vector<std::string>{"ftp"}, "ftp://"));
    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "bt", std::vector<std::string>{"magnet", "torrent"}, "magnet:"));

    EXPECT_EQ(manager.handler_count(), 3u);

    EXPECT_NE(manager.get_handler("http"), nullptr);
    EXPECT_NE(manager.get_handler("ftp"), nullptr);
    EXPECT_NE(manager.get_handler("bt"), nullptr);
}

// Added: register the same plugin twice
TEST(ProtocolRegistryTest, RegisterDuplicatePlugin) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http"}, "http://"));

    auto* first = manager.get_handler("http");
    ASSERT_NE(first, nullptr);

    // Try to register a plugin with the same name
    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http"}, "http://"));

    EXPECT_EQ(manager.handler_count(), 1u);

    auto* second = manager.get_handler("http");
    EXPECT_NE(second, nullptr);
}

// Added: fetch a non-existent plugin
TEST(ProtocolRegistryTest, GetNonExistentPlugin) {
    falcon::ProtocolRegistry manager;

    EXPECT_EQ(manager.get_handler("nonexistent"), nullptr);
    EXPECT_EQ(manager.get_handler_for_url("nonexistent://test"), nullptr);
}

// Null-pointer registration guard: ignore silently instead of crashing
TEST(ProtocolRegistryTest, RegisterNullHandlerIsIgnored) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(nullptr);

    EXPECT_TRUE(manager.supported_protocols().empty());
    EXPECT_EQ(manager.get_handler("any"), nullptr);
}

// Note: Unload functionality removed from ProtocolRegistry
// Handlers are designed to be registered once and remain for the lifetime
// TEST(ProtocolRegistryTest, UnloadNonExistentHandler) {
//     falcon::ProtocolRegistry manager;
//     // ProtocolRegistry doesn't provide unload functionality
// }

// Added: supported protocols list
TEST(ProtocolRegistryTest, SupportedProtocolsList) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "http://"));
    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "ftp", std::vector<std::string>{"ftp"}, "ftp://"));

    auto protocols = manager.supported_protocols();

    EXPECT_EQ(protocols.size(), 2u);
    EXPECT_TRUE(std::find(protocols.begin(), protocols.end(), std::string("http")) != protocols.end());
    EXPECT_TRUE(std::find(protocols.begin(), protocols.end(), std::string("ftp")) != protocols.end());
}

// Added: supported URL schemes
TEST(ProtocolRegistryTest, SupportedSchemesList) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "http://"));
    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "ftp", std::vector<std::string>{"ftp"}, "ftp://"));

    auto schemes = manager.supported_schemes();

    EXPECT_EQ(schemes.size(), 3u);
    EXPECT_TRUE(std::find(schemes.begin(), schemes.end(), std::string("http")) != schemes.end());
    EXPECT_TRUE(std::find(schemes.begin(), schemes.end(), std::string("https")) != schemes.end());
    EXPECT_TRUE(std::find(schemes.begin(), schemes.end(), std::string("ftp")) != schemes.end());
}

// Added: route a URL to the correct plugin
TEST(ProtocolRegistryTest, RouteUrlToCorrectPlugin) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "http"));
    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "ftp", std::vector<std::string>{"ftp"}, "ftp://"));

    auto* http_plugin = manager.get_handler_for_url("http://example.com/file.zip");
    ASSERT_NE(http_plugin, nullptr);
    EXPECT_EQ(http_plugin->protocol_name(), "http");

    auto* https_plugin = manager.get_handler_for_url("https://example.com/file.zip");
    ASSERT_NE(https_plugin, nullptr);
    EXPECT_EQ(https_plugin->protocol_name(), "http");

    auto* ftp_plugin = manager.get_handler_for_url("ftp://example.com/file.zip");
    ASSERT_NE(ftp_plugin, nullptr);
    EXPECT_EQ(ftp_plugin->protocol_name(), "ftp");
}

// Added: invalid URL handling
TEST(ProtocolRegistryTest, HandleInvalidUrl) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http"}, "http://"));

    // Empty URL
    EXPECT_EQ(manager.get_handler_for_url(""), nullptr);

    // URL without a scheme
    EXPECT_EQ(manager.get_handler_for_url("example.com/file.zip"), nullptr);

    // Unsupported protocol
    EXPECT_EQ(manager.get_handler_for_url("unsupported://test"), nullptr);
}

// Added: plugin priority tests
TEST(ProtocolRegistryTest, PluginPriority) {
    falcon::ProtocolRegistry manager;

    // Create a plugin that handles multiple protocols
    class UniversalHandler final : public falcon::IProtocolHandler {
    public:
        [[nodiscard]] std::string protocol_name() const override { return "universal"; }
        [[nodiscard]] std::vector<std::string> supported_schemes() const override {
            return {"http", "https", "ftp"};
        }

        [[nodiscard]] bool can_handle(const std::string&) const override { return true; }

        [[nodiscard]] falcon::FileInfo get_file_info(const std::string& url,
                                                     const falcon::DownloadOptions&) override {
            falcon::FileInfo info;
            info.url = url;
            return info;
        }

        void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
        void pause(falcon::DownloadTask::Ptr) override {}
        void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
        void cancel(falcon::DownloadTask::Ptr) override {}
    };

    manager.register_handler(std::make_unique<UniversalHandler>());

    auto* plugin = manager.get_handler_for_url("http://example.com");
    ASSERT_NE(plugin, nullptr);
    EXPECT_EQ(plugin->protocol_name(), "universal");
}

// Added: concurrent plugin registration
TEST(ProtocolRegistryTest, ConcurrentPluginRegistration) {
    falcon::ProtocolRegistry manager;

    std::vector<std::thread> threads;

    for (int i = 0; i < 10; ++i) {
        threads.emplace_back([this, i, &manager]() {
            auto plugin = std::make_unique<DummyProtocolHandler>(
                "plugin_" + std::to_string(i),
                std::vector<std::string>{"scheme" + std::to_string(i)},
                "scheme" + std::to_string(i) + "://");
            manager.register_handler(std::move(plugin));
        });
    }

    for (auto& t : threads) {
        t.join();
    }

    EXPECT_EQ(manager.handler_count(), 10u);
}

// Note: Unload functionality removed from ProtocolRegistry
// TEST(ProtocolRegistryTest, UnloadAllHandlers) {
//     falcon::ProtocolRegistry manager;
//     // ProtocolRegistry doesn't provide unload functionality
// }

// Added: plugin info query
TEST(ProtocolRegistryTest, PluginInformation) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "http://"));

    auto* plugin = manager.get_handler("http");
    ASSERT_NE(plugin, nullptr);

    EXPECT_EQ(plugin->protocol_name(), "http");

    auto schemes = plugin->supported_schemes();
    EXPECT_EQ(schemes.size(), 2u);
    EXPECT_EQ(schemes[0], "http");
    EXPECT_EQ(schemes[1], "https");

    EXPECT_TRUE(plugin->can_handle("http://example.com"));
    EXPECT_FALSE(plugin->can_handle("ftp://example.com"));
}

// Added: boundary case - empty protocol name
TEST(ProtocolRegistryTest, EmptyProtocolName) {
    falcon::ProtocolRegistry manager;

    auto plugin = std::make_unique<DummyProtocolHandler>(
        "", std::vector<std::string>{}, "");

    // Try to register a plugin with an empty protocol name
    manager.register_handler(std::move(plugin));

    // Document current behavior: the registry stores it as-is and can fetch it by empty name
    auto* retrieved = manager.get_handler("");
    EXPECT_NE(retrieved, nullptr);
    EXPECT_FALSE(retrieved->can_handle("http://example.com"));
}

// Added: special characters in protocol names
TEST(ProtocolRegistryTest, SpecialCharactersInProtocol) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "my-custom.protocol", std::vector<std::string>{"my-custom"}, "my-custom://"));

    auto* plugin = manager.get_handler("my-custom.protocol");
    ASSERT_NE(plugin, nullptr);
    EXPECT_EQ(plugin->protocol_name(), "my-custom.protocol");
}

// Added: case-sensitivity tests
TEST(ProtocolRegistryTest, CaseSensitivity) {
    falcon::ProtocolRegistry manager;

    manager.register_handler(std::make_unique<DummyProtocolHandler>(
        "HTTP", std::vector<std::string>{"HTTP"}, "HTTP://"));

    auto* upper = manager.get_handler("HTTP");
    EXPECT_NE(upper, nullptr);

    // Verify case sensitivity: lowercase "http" does not match an uppercase registration
    auto* lower = manager.get_handler("http");
    EXPECT_EQ(lower, nullptr);
}

// Added: stress test registering many plugins
TEST(ProtocolRegistryTest, ManyPluginsStressTest) {
    falcon::ProtocolRegistry manager;

    constexpr int plugin_count = 100;

    for (int i = 0; i < plugin_count; ++i) {
        manager.register_handler(std::make_unique<DummyProtocolHandler>(
            "plugin_" + std::to_string(i),
            std::vector<std::string>{"scheme" + std::to_string(i)},
            "scheme" + std::to_string(i) + "://"));
    }

    EXPECT_EQ(manager.handler_count(), plugin_count);

    // Verify every plugin can be retrieved correctly
    for (int i = 0; i < plugin_count; ++i) {
        auto* plugin = manager.get_handler("plugin_" + std::to_string(i));
        ASSERT_NE(plugin, nullptr);
        EXPECT_EQ(plugin->protocol_name(), "plugin_" + std::to_string(i));
    }
}

TEST(ProtocolRegistryTest, NativeFactoryHintsReplacementAndErrorPaths) {
    falcon::ProtocolRegistry registry;

    // Invalid registrations are ignored.
    registry.register_session_factory({});
    falcon::NativeProtocolRegistration no_factory;
    no_factory.protocol_name = "noop";
    registry.register_session_factory(no_factory);
    EXPECT_FALSE(registry.has_native_protocol_for_url("noop://example/file"));

    int replacement_generation = 0;
    auto make_entry = [&](int generation) {
        falcon::NativeProtocolRegistration entry;
        entry.protocol_name = "hls";
        entry.supported_schemes = {"http", "https"};
        entry.can_handle = [](const std::string&) { return true; };
        entry.create_session = [&, generation](const falcon::TransferSessionParameters&)
            -> std::unique_ptr<falcon::TransferSession> {
            replacement_generation = generation;
            return nullptr;
        };
        return entry;
    };
    registry.register_session_factory(make_entry(1));
    registry.register_session_factory(make_entry(2));
    EXPECT_TRUE(registry.has_native_protocol_for_url("https://example/a.m3u8", "hls"));
    EXPECT_TRUE(registry.has_native_protocol_for_url("https://example/a", "m3u8"));
    EXPECT_THROW(
        registry.create_native_session("https://example/a", {}, "hls"),
        falcon::UnsupportedProtocolException);
    EXPECT_EQ(replacement_generation, 2);

    falcon::NativeProtocolRegistration dash;
    dash.protocol_name = "dash";
    dash.supported_schemes = {"http", "https"};
    dash.can_handle = [](const std::string&) { return true; };
    dash.create_session = [](const falcon::TransferSessionParameters&)
        -> std::unique_ptr<falcon::TransferSession> { return nullptr; };
    registry.register_session_factory(dash);
    EXPECT_TRUE(registry.has_native_protocol_for_url("https://example/a", "dash"));
    EXPECT_TRUE(registry.has_native_protocol_for_url("https://example/a", "mpd"));

    auto protocols = registry.supported_protocols();
    EXPECT_NE(std::find(protocols.begin(), protocols.end(), "hls"), protocols.end());
    EXPECT_NE(std::find(protocols.begin(), protocols.end(), "dash"), protocols.end());

    // URL-extension routing and the no-factory error use strict matchers.
    falcon::ProtocolRegistry strict;
    falcon::NativeProtocolRegistration hls_only;
    hls_only.protocol_name = "hls";
    hls_only.can_handle = [](const std::string& url) {
        return url.find(".m3u8") != std::string::npos;
    };
    hls_only.create_session = [](const falcon::TransferSessionParameters&)
        -> std::unique_ptr<falcon::TransferSession> { return nullptr; };
    strict.register_session_factory(hls_only);
    falcon::NativeProtocolRegistration dash_only;
    dash_only.protocol_name = "dash";
    dash_only.can_handle = [](const std::string& url) {
        return url.find(".mpd") != std::string::npos;
    };
    dash_only.create_session = [](const falcon::TransferSessionParameters&)
        -> std::unique_ptr<falcon::TransferSession> { return nullptr; };
    strict.register_session_factory(dash_only);
    EXPECT_TRUE(strict.has_native_protocol_for_url("https://example/a.m3u8"));
    EXPECT_TRUE(strict.has_native_protocol_for_url("https://example/a.mpd"));
    EXPECT_FALSE(strict.has_native_protocol_for_url("https://example/plain.bin"));
    EXPECT_THROW(
        strict.create_native_session("https://example/plain.bin", {}),
        falcon::UnsupportedProtocolException);

    // DASH manifest handler routing wins over a generic HTTP handler.
    falcon::ProtocolRegistry handlers;
    handlers.register_handler(std::make_unique<DummyProtocolHandler>(
        "http", std::vector<std::string>{"http", "https"}, "https://"));
    handlers.register_handler(std::make_unique<DummyProtocolHandler>(
        "dash", std::vector<std::string>{"http", "https"}, "https://"));
    auto* handler = handlers.get_handler_for_url("https://example/stream.mpd");
    ASSERT_NE(handler, nullptr);
    EXPECT_EQ(handler->protocol_name(), "dash");
}
