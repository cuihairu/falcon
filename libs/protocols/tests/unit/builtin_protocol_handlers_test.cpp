// Test that register_builtin_protocol_handlers() registers the correct
// protocol handlers when falcon_protocols is linked.

#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/protocol_handler.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <string>
#include <thread>
#include <vector>

#if defined(FALCON_ENABLE_BT_PLUGIN) && defined(FALCON_USE_LIBTORRENT)
#include "../plugins/bittorrent/bittorrent_plugin.hpp"
#endif

TEST(BuiltinProtocolHandlersTest, BuiltinProtocolDescriptionReflectsRegistryIntegration) {
    const auto protocols = falcon::describe_builtin_protocols();
    EXPECT_FALSE(protocols.empty());

    const auto find_protocol = [&](const std::string& name) {
        return std::find_if(protocols.begin(), protocols.end(),
                            [&](const falcon::BuiltinProtocolInfo& info) {
                                return info.protocol == name;
                            });
    };

    const auto http_it = find_protocol("http");
    ASSERT_NE(http_it, protocols.end());
#if defined(FALCON_ENABLE_HTTP) || defined(FALCON_ENABLE_HTTP_PLUGIN)
    EXPECT_TRUE(http_it->compiled_in);
    EXPECT_TRUE(http_it->registry_integrated);
#else
    EXPECT_FALSE(http_it->compiled_in);
    EXPECT_FALSE(http_it->registry_integrated);
#endif

    const auto bt_it = find_protocol("bittorrent");
    ASSERT_NE(bt_it, protocols.end());
#ifdef FALCON_ENABLE_BT_PLUGIN
    EXPECT_TRUE(bt_it->compiled_in);
    EXPECT_FALSE(bt_it->registry_integrated);
#else
    EXPECT_FALSE(bt_it->compiled_in);
    EXPECT_FALSE(bt_it->registry_integrated);
#endif
}

TEST(BuiltinProtocolHandlersTest, LoadBuiltinHandlersRegistersHttpWhenEnabled) {
#if defined(FALCON_ENABLE_HTTP) || defined(FALCON_ENABLE_HTTP_PLUGIN)
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    EXPECT_NE(registry.get_handler("http"), nullptr);

    auto protocols = registry.supported_protocols();
    EXPECT_NE(std::find(protocols.begin(), protocols.end(), "http"),
              protocols.end());
#else
    GTEST_SKIP() << "HTTP handler not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, BitTorrentHandlerDoesNotListenBeforeSession) {
#if defined(FALCON_ENABLE_BT_PLUGIN) && defined(FALCON_USE_LIBTORRENT)
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);
    auto* handler = registry.get_handler("bittorrent");
    ASSERT_NE(handler, nullptr);
    auto* bt = dynamic_cast<falcon::protocols::BitTorrentHandler*>(handler);
    ASSERT_NE(bt, nullptr);
    // libtorrent binds listen sockets asynchronously on its network thread, so
    // watch the port for a short window instead of trusting a single instant.
    std::uint16_t observed_port = 0;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(500);
    while (std::chrono::steady_clock::now() < deadline) {
        observed_port = bt->listen_port();
        if (observed_port != 0) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    EXPECT_EQ(observed_port, 0)
        << "builtin handler registration must not open BT listeners before authorization";
#else
    GTEST_SKIP() << "libtorrent-backed BT handler not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, LoadBuiltinHandlersRegistersFtpWhenEnabled) {
#ifdef FALCON_ENABLE_FTP_PLUGIN
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    EXPECT_NE(registry.get_handler("ftp"), nullptr);

    auto protocols = registry.supported_protocols();
    EXPECT_NE(std::find(protocols.begin(), protocols.end(), "ftp"),
              protocols.end());
#else
    GTEST_SKIP() << "FTP handler not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, SupportedSchemesIncludeHttpHttps) {
#if defined(FALCON_ENABLE_HTTP) || defined(FALCON_ENABLE_HTTP_PLUGIN)
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    auto schemes = registry.supported_schemes();
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), "http"), schemes.end());
    EXPECT_NE(std::find(schemes.begin(), schemes.end(), "https"),
              schemes.end());
#else
    GTEST_SKIP() << "HTTP plugin not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, CanHandleHttpUrl) {
#if defined(FALCON_ENABLE_HTTP) || defined(FALCON_ENABLE_HTTP_PLUGIN)
    falcon::ProtocolRegistry manager;
    falcon::register_builtin_protocol_handlers(manager);

    EXPECT_TRUE(manager.supports_url("http://example.com/file.zip"));
    EXPECT_TRUE(manager.supports_url("https://example.com/file.zip"));
#else
    GTEST_SKIP() << "HTTP plugin not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, GetPluginByUrlRoutesCorrectly) {
#if defined(FALCON_ENABLE_HTTP) || defined(FALCON_ENABLE_HTTP_PLUGIN)
    falcon::ProtocolRegistry manager;
    falcon::register_builtin_protocol_handlers(manager);

    auto* handler = manager.get_handler_for_url("http://example.com/file.zip");
    ASSERT_NE(handler, nullptr);
    EXPECT_EQ(handler->protocol_name(), "http");

    auto* https_handler =
        manager.get_handler_for_url("https://example.com/file.zip");
    ASSERT_NE(https_handler, nullptr);
    EXPECT_EQ(https_handler->protocol_name(), "http");
#else
    GTEST_SKIP() << "HTTP plugin not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, LoadBuiltinHandlersRegistersMetalinkWhenEnabled) {
#ifdef FALCON_ENABLE_METALINK_PLUGIN
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    ASSERT_NE(registry.get_handler("metalink"), nullptr);

    auto protocols = registry.supported_protocols();
    EXPECT_NE(std::find(protocols.begin(), protocols.end(), "metalink"),
              protocols.end());
#else
    GTEST_SKIP() << "Metalink handler not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, MetalinkUrlRoutesBeforeGenericHttp) {
#ifdef FALCON_ENABLE_METALINK_PLUGIN
    falcon::ProtocolRegistry manager;
    falcon::register_builtin_protocol_handlers(manager);

    auto* handler = manager.get_handler_for_url(
        "http://mirror.example.com/ubuntu.iso.meta4");
    ASSERT_NE(handler, nullptr);
    EXPECT_EQ(handler->protocol_name(), "metalink");

    auto* metalink_handler = manager.get_handler_for_url(
        "https://example.com/dir/pkg.metalink");
    ASSERT_NE(metalink_handler, nullptr);
    EXPECT_EQ(metalink_handler->protocol_name(), "metalink");

    // A plain URL without a metalink suffix is not intercepted; the HTTP
    // handler is not registered in builds without libcurl.
    auto* plain = manager.get_handler_for_url("http://example.com/file.zip");
#ifdef FALCON_USE_CURL
    ASSERT_NE(plain, nullptr);
    EXPECT_EQ(plain->protocol_name(), "http");
#else
    EXPECT_EQ(plain, nullptr);
#endif
#else
    GTEST_SKIP() << "Metalink handler not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, MetalinkUsesTransferSessionProvider) {
#ifdef FALCON_ENABLE_METALINK_PLUGIN
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    auto* handler = registry.get_handler("metalink");
    ASSERT_NE(handler, nullptr);
    EXPECT_NE(dynamic_cast<falcon::ITransferSessionProvider*>(handler), nullptr);
#else
    GTEST_SKIP() << "Metalink handler not enabled";
#endif
}

TEST(BuiltinProtocolHandlersTest, AllRegisteredHandlersUseTransferSessions) {
    falcon::ProtocolRegistry registry;
    falcon::register_builtin_protocol_handlers(registry);

    for (const auto& protocol : registry.supported_protocols()) {
        auto* handler = registry.get_handler(protocol);
        ASSERT_NE(handler, nullptr) << protocol;
        EXPECT_NE(dynamic_cast<falcon::ITransferSessionProvider*>(handler), nullptr)
            << protocol;
    }
}


#if defined(FALCON_ENABLE_HTTP) || defined(FALCON_ENABLE_HTTP_PLUGIN)
#include "plugins/http/http_handler.hpp"
#include "scripted_http_server.hpp"
#include <falcon/download_task.hpp>
#include <falcon/task_manager.hpp>
#include <falcon/protocol_registry.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

TEST(BuiltinNativeFactoryRouteTest, FactoryOnlyHttpDownloadRunsThroughTaskManager) {
    using falcon::testscripts::FakeResponse;
    using falcon::testscripts::ScriptedHttpServer;
    ScriptedHttpServer server;
    server.start();
    const std::string body = "builtin native factory payload\n";
    server.set_response("/native.bin",
                        FakeResponse{200, "OK", {}, body, false, {}, false, false, 0, {}});

    auto http = std::make_shared<falcon::protocols::HttpHandler>();
    falcon::ProtocolRegistry registry;
    // register only native session factory, no IProtocolHandler in legacy handlers_ table
    falcon::NativeProtocolRegistration reg;
    reg.protocol_name = "http";
    reg.supported_schemes = {"http", "https"};
    reg.can_handle = [http](const std::string& url) { return http->can_handle(url); };
    reg.create_session = [http](const falcon::TransferSessionParameters& p) {
        return http->create_session(p);
    };
    registry.register_session_factory(std::move(reg));

    EXPECT_EQ(registry.get_handler_for_url(server.url("/native.bin")), nullptr);
    ASSERT_TRUE(registry.has_native_protocol_for_url(server.url("/native.bin")));

    falcon::TaskManagerConfig cfg;
    cfg.node_id = "native-factory-http";
    cfg.cleanup_interval = std::chrono::seconds{0};
    falcon::TaskManager manager(cfg);
    manager.set_protocol_registry(&registry);
    manager.start();

    const auto out = std::filesystem::temp_directory_path() / "falcon-104j-native-route.bin";
    std::error_code ec;
    std::filesystem::remove(out, ec);

    auto task = std::make_shared<falcon::DownloadTask>(6301, server.url("/native.bin"),
                                                       falcon::DownloadOptions{});
    falcon::DownloadOptions opts;
    opts.max_connections = 1;
    opts.resume_enabled = false;
    task = std::make_shared<falcon::DownloadTask>(6301, server.url("/native.bin"), opts);
    task->set_output_path(out.string());
    manager.add_task(task);
    ASSERT_TRUE(manager.start_task(6301));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(20)));
    EXPECT_EQ(task->status(), falcon::TaskStatus::Completed) << task->error_message();

    std::ifstream got(out, std::ios::binary);
    std::string content((std::istreambuf_iterator<char>(got)), {});
    EXPECT_EQ(content, body);
    std::filesystem::remove(out, ec);
    manager.stop();
    server.stop();
}
#endif
