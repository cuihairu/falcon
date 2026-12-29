/**
 * @file resource_search_deadline_test.cpp
 * @brief 搜索提供方整次超时、取消与部分失败隔离（ARCH-025）
 */

#include <falcon/drives/resource_search.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <memory>
#include <future>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::search::ISearchProvider;
using falcon::search::ResourceSearchManager;
using falcon::search::SearchQuery;
using falcon::search::SearchResult;

class FakeProvider final : public ISearchProvider {
public:
    FakeProvider(std::string name, std::chrono::milliseconds delay,
                 bool fail, std::shared_ptr<std::atomic<bool>> cancel = nullptr)
        : name_(std::move(name)), delay_(delay), fail_(fail),
          cancel_(std::move(cancel)) {}

    std::string name() const override { return name_; }
    bool is_available() override { return true; }
    int get_delay() const override { return dispatch_delay; }
    int dispatch_delay = 0;

    std::vector<SearchResult> search(const SearchQuery& query) override {
        ++calls;
        const auto step = std::chrono::milliseconds(10);
        for (auto waited = std::chrono::milliseconds(0); waited < delay_;
             waited += step) {
            if (query.cancel && query.cancel->load(std::memory_order_relaxed)) {
                return {};
            }
            if (cancel_ && cancel_->load(std::memory_order_relaxed)) {
                return {};
            }
            std::this_thread::sleep_for(step);
        }
        if (fail_) throw std::runtime_error("provider " + name_ + " failed");
        SearchResult r;
        r.title = name_;
        r.url = "https://example.com/" + name_ + "?q=" + query.keyword;
        r.confidence = 0.9;
        return {r};
    }

    std::atomic<int> calls{0};

private:
    std::string name_;
    std::chrono::milliseconds delay_;
    bool fail_;
    std::shared_ptr<std::atomic<bool>> cancel_;
};

} // namespace

TEST(ResourceSearchDeadlineTest, OverallTimeoutKeepsFastResults) {
    ResourceSearchManager manager;
    manager.set_search_concurrency(2);
    manager.register_provider(std::make_unique<FakeProvider>(
        "fast", std::chrono::milliseconds(0), false));
    manager.register_provider(std::make_unique<FakeProvider>(
        "slow", std::chrono::milliseconds(2000), false));

    SearchQuery query;
    query.keyword = "ubuntu";
    query.limit = 10;
    query.overall_timeout_ms = 120;
    std::vector<std::string> failures;
    query.failed_providers = &failures;

    const auto started = std::chrono::steady_clock::now();
    const auto results = manager.search_all(query);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();

    ASSERT_EQ(results.size(), 1u);
    EXPECT_EQ(results[0].title, "fast");
    EXPECT_LT(elapsed, 1500);
    EXPECT_FALSE(failures.empty());
}

TEST(ResourceSearchDeadlineTest, SlowFirstProviderDoesNotHideReadyResults) {
    ResourceSearchManager manager;
    manager.set_search_concurrency(2);
    manager.register_provider(std::make_unique<FakeProvider>(
        "slow", std::chrono::milliseconds(1500), false));
    manager.register_provider(std::make_unique<FakeProvider>(
        "fast", std::chrono::milliseconds(0), false));
    SearchQuery query;
    query.keyword = "ubuntu";
    query.limit = 10;
    query.overall_timeout_ms = 150;
    const auto rows = manager.search_all(query);
    ASSERT_EQ(rows.size(), 1u);
    EXPECT_EQ(rows.front().title, "fast");
}

TEST(ResourceSearchDeadlineTest, CancelStopsDispatchBeforeProvidersRun) {
    auto cancel = std::make_shared<std::atomic<bool>>(true);
    ResourceSearchManager manager;
    manager.set_search_concurrency(2);
    auto* provider = new FakeProvider("fast", std::chrono::milliseconds(0),
                                      false, cancel);
    manager.register_provider(std::unique_ptr<ISearchProvider>(provider));

    SearchQuery query;
    query.keyword = "ubuntu";
    query.cancel = cancel;
    std::vector<std::string> failures;
    query.failed_providers = &failures;

    EXPECT_TRUE(manager.search_all(query).empty());
    EXPECT_EQ(provider->calls.load(), 0);
    EXPECT_FALSE(failures.empty());
}

TEST(ResourceSearchDeadlineTest, CancellationInterruptsDelayBeforeNextProvider) {
    ResourceSearchManager manager;
    auto first = std::make_unique<FakeProvider>("first", std::chrono::milliseconds(0), false);
    auto second = std::make_unique<FakeProvider>("second", std::chrono::milliseconds(0), false);
    first->dispatch_delay = 2000;
    auto* started = first.get();
    auto* queued = second.get();
    manager.register_provider(std::move(first));
    manager.register_provider(std::move(second));
    SearchQuery query;
    query.cancel = std::make_shared<std::atomic<bool>>(false);
    auto search = std::async(std::launch::async, [&] { return manager.search_all(query); });
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (!started->calls.load() && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    EXPECT_EQ(started->calls.load(), 1);
    query.cancel->store(true);
    EXPECT_EQ(search.wait_for(std::chrono::milliseconds(500)), std::future_status::ready);
    search.get();
    EXPECT_EQ(queued->calls.load(), 0);
}

TEST(ResourceSearchDeadlineTest, PartialProviderFailureKeepsHealthyResultsAndLimit) {
    ResourceSearchManager manager;
    manager.set_search_concurrency(3);
    manager.register_provider(std::make_unique<FakeProvider>(
        "broken", std::chrono::milliseconds(0), true));
    manager.register_provider(std::make_unique<FakeProvider>(
        "good-a", std::chrono::milliseconds(0), false));
    manager.register_provider(std::make_unique<FakeProvider>(
        "good-b", std::chrono::milliseconds(0), false));

    SearchQuery query;
    query.keyword = "movie";
    query.limit = 1;
    std::vector<std::string> failures;
    query.failed_providers = &failures;

    const auto results = manager.search_all(query);
    ASSERT_EQ(results.size(), 1u);
    EXPECT_NE(results[0].title, "broken");
    ASSERT_EQ(failures.size(), 1u);
    EXPECT_NE(failures[0].find("broken"), std::string::npos);
}
