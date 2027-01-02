#include <falcon/abi/plugin_helpers.hpp>

#include <gtest/gtest.h>

#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>

namespace {

int g_host_alloc_calls = 0;
int g_host_free_calls = 0;

void* host_allocate(void*, size_t bytes) {
    ++g_host_alloc_calls;
    return std::malloc(bytes ? bytes : 1);
}

void host_deallocate(void*, void* ptr) {
    ++g_host_free_calls;
    std::free(ptr);
}

}  // namespace

TEST(AbiPluginHelpersTest, HostApiFallbackAndInjectedTable) {
    falcon::abi::HostApi::set(nullptr);
    const auto* fallback = falcon::abi::HostApi::effective();
    ASSERT_NE(fallback, nullptr);
    ASSERT_NE(fallback->allocate, nullptr);
    ASSERT_NE(fallback->deallocate, nullptr);
    void* zero = fallback->allocate(nullptr, 0);
    ASSERT_NE(zero, nullptr);
    fallback->deallocate(nullptr, zero);

    falcon_host_api set_api{};
    set_api.abi_version = FALCON_PLUGIN_ABI_VERSION;
    set_api.allocate = &host_allocate;
    falcon::abi::HostApi::set(&set_api);
    // Incomplete host table must fall back to the process-local allocator.
    EXPECT_EQ(falcon::abi::HostApi::effective(), fallback);

    set_api.deallocate = &host_deallocate;
    g_host_alloc_calls = 0;
    g_host_free_calls = 0;
    const auto* injected = falcon::abi::HostApi::effective();
    ASSERT_EQ(injected, &set_api);
    void* block = injected->allocate(nullptr, 16);
    ASSERT_NE(block, nullptr);
    injected->deallocate(nullptr, block);
    EXPECT_EQ(g_host_alloc_calls, 1);
    EXPECT_EQ(g_host_free_calls, 1);

    falcon::abi::HostApi::set(nullptr);
}

TEST(AbiPluginHelpersTest, ArenaRegistryIsKeyedByOutputAddress) {
    int first_key = 0;
    int second_key = 0;
    auto* first = falcon::abi::ArenaRegistry::acquire(&first_key);
    auto* second = falcon::abi::ArenaRegistry::acquire(&second_key);
    ASSERT_NE(first, nullptr);
    ASSERT_NE(second, nullptr);
    EXPECT_NE(first, second);
    const auto dup = first->dup("alpha");
    EXPECT_EQ(std::string(dup.data, dup.size), "alpha");

    auto* replacement = falcon::abi::ArenaRegistry::acquire(&first_key);
    EXPECT_NE(replacement, nullptr);
    falcon::abi::ArenaRegistry::release(&first_key);
    falcon::abi::ArenaRegistry::release(&first_key);  // unknown key is a no-op
    falcon::abi::ArenaRegistry::release(&second_key);
}

TEST(AbiPluginHelpersTest, FillKvArrayAndExceptionIsolation) {
    uint32_t count = 99;
    EXPECT_EQ(falcon::abi::fill_kv_array(nullptr, {{"a", "b"}}, count), nullptr);
    EXPECT_EQ(count, 0u);

    int key = 0;
    auto* arena = falcon::abi::ArenaRegistry::acquire(&key);
    ASSERT_NE(arena, nullptr);
    EXPECT_EQ(falcon::abi::fill_kv_array(arena, {}, count), nullptr);
    EXPECT_EQ(count, 0u);

    const std::map<std::string, std::string> values{{"k1", "v1"}, {"k2", "v2"}};
    auto* items = falcon::abi::fill_kv_array(arena, values, count);
    ASSERT_NE(items, nullptr);
    ASSERT_EQ(count, 2u);
    EXPECT_EQ(std::string(items[0].key.data, items[0].key.size), "k1");
    EXPECT_EQ(std::string(items[0].value.data, items[0].value.size), "v1");
    EXPECT_EQ(std::string(items[1].key.data, items[1].key.size), "k2");
    EXPECT_EQ(std::string(items[1].value.data, items[1].value.size), "v2");
    falcon::abi::ArenaRegistry::release(&key);

    EXPECT_EQ(falcon::abi::invoke_or([] { return 42; }, -1), 42);
    EXPECT_EQ(falcon::abi::invoke_or([]() -> int {
        throw std::runtime_error("boom");
    }, -1), -1);

    bool called = false;
    falcon::abi::invoke_void([&] { called = true; });
    EXPECT_TRUE(called);
    falcon::abi::invoke_void([] { throw std::runtime_error("boom"); });
}
