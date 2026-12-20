// Test that register_builtin_protocol_handlers() registers the correct
// protocol handlers when falcon_protocols is linked.

#include <falcon/protocols/builtin_handlers.hpp>
#include <falcon/protocol_handler.hpp>

#include <gtest/gtest.h>

#include <algorithm>
#include <string>
#include <vector>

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

    // 无后缀的普通 URL 不受截获影响(HTTP 插件在无 libcurl 的构建里不注册)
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
