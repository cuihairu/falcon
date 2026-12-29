/**
 * @file resource_search.cpp
 * @brief 资源搜索门面：调度/去重/排序留在门面，网络与 JSON 解析由插件提供
 *
 * 门面不链接 curl / nlohmann_json。所有跨界数据经稳定 C ABI 编组。
 */
#include <falcon/drives/resource_search.hpp>
#include <falcon/drives/plugin_loader.hpp>
#include <falcon/abi/marshal.hpp>
#include <falcon/logger.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <future>
#include <iterator>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

namespace falcon {
namespace search {

namespace {

std::vector<falcon_kv> kv_from_kv_array(const falcon_kv_array& array) {
    std::vector<falcon_kv> out;
    out.reserve(array.count);
    if (array.items) {
        for (uint32_t i = 0; i < array.count; ++i) out.push_back(array.items[i]);
    }
    return out;
}

/// 排序权重清洗（todo UI-FIND-001）：负值/NaN 按 0（不加权），封顶防
/// inf×0=NaN 破坏排序的严格弱序——手改 engines.json 写出极端值时排序不崩
double ranking_weight(double weight) {
    if (!(weight >= 0.0)) return 0.0;  // 覆盖 NaN 与负数
    constexpr double kMaxWeight = 100.0;
    return weight < kMaxWeight ? weight : kMaxWeight;
}

SearchEngineConfig engine_from_abi(const falcon_search_engine_config& raw) {
    SearchEngineConfig config;
    config.name = abi::copy(raw.name);
    config.base_url = abi::copy(raw.base_url);
    config.search_path = abi::copy(raw.search_path);
    if (raw.headers) {
        for (uint32_t i = 0; i < raw.header_count; ++i) {
            config.headers[abi::copy(raw.headers[i].key)] = abi::copy(raw.headers[i].value);
        }
    }
    if (raw.params) {
        for (uint32_t i = 0; i < raw.param_count; ++i) {
            config.params[abi::copy(raw.params[i].key)] = abi::copy(raw.params[i].value);
        }
    }
    config.encoding = abi::copy(raw.encoding);
    config.delay_ms = raw.delay_ms;
    config.enabled = raw.enabled;
    config.weight = raw.weight;
    config.response_format = abi::copy(raw.response_format);
    if (raw.selectors) {
        for (uint32_t i = 0; i < raw.selector_count; ++i) {
            config.selectors[abi::copy(raw.selectors[i].key)] =
                abi::copy(raw.selectors[i].value);
        }
    }
    config.path_pattern = abi::copy(raw.path_pattern);
    return config;
}

SearchResult result_from_abi(const falcon_search_result& raw) {
    SearchResult result;
    result.title = abi::copy(raw.title);
    result.url = abi::copy(raw.url);
    result.source = abi::copy(raw.source);
    result.size = static_cast<size_t>(raw.size);
    result.type = abi::copy(raw.type);
    result.seeds = raw.seeds;
    result.peers = raw.peers;
    result.confidence = raw.confidence;
    result.hash = abi::copy(raw.hash);
    result.publish_date = abi::copy(raw.publish_date);
    if (raw.metadata.items) {
        for (uint32_t i = 0; i < raw.metadata.count; ++i) {
            result.metadata[abi::copy(raw.metadata.items[i].key)] =
                abi::copy(raw.metadata.items[i].value);
        }
    }
    return result;
}

/** 由 C ABI 服务支撑的搜索提供者。 */
class PluginSearchProvider final : public ISearchProvider {
public:
    PluginSearchProvider(const falcon_search_service* service,
                         SearchEngineConfig config)
        : service_(service), config_(std::move(config)) {
        // raw_ 的字符串视图必须指向本对象持有的稳定存储（config_ 成员），
        // 不能指向调用方的临时 map——后者在 load_config 循环结束后即销毁。
        header_kv_ = abi::to_kv(config_.headers);
        param_kv_ = abi::to_kv(config_.params);
        selector_kv_ = abi::to_kv(config_.selectors);
        raw_.name = abi::view(config_.name);
        raw_.base_url = abi::view(config_.base_url);
        raw_.search_path = abi::view(config_.search_path);
        raw_.headers = header_kv_.empty() ? nullptr : header_kv_.data();
        raw_.header_count = static_cast<uint32_t>(header_kv_.size());
        raw_.params = param_kv_.empty() ? nullptr : param_kv_.data();
        raw_.param_count = static_cast<uint32_t>(param_kv_.size());
        raw_.encoding = abi::view(config_.encoding);
        raw_.delay_ms = config_.delay_ms;
        raw_.enabled = config_.enabled;
        raw_.weight = config_.weight;
        raw_.response_format = abi::view(config_.response_format);
        raw_.selectors = selector_kv_.empty() ? nullptr : selector_kv_.data();
        raw_.selector_count = static_cast<uint32_t>(selector_kv_.size());
        raw_.path_pattern = abi::view(config_.path_pattern);
    }

    std::string name() const override { return config_.name; }

    std::vector<SearchResult> search(const SearchQuery& query) override {
        if (!service_ || !service_->search_one || !service_->free_results) return {};
        falcon_search_query q{};
        q.keyword = abi::view(query.keyword);
        q.category = abi::view(query.category);
        q.min_size = query.min_size;
        q.max_size = query.max_size;
        q.min_seeds = query.min_seeds;
        q.limit = query.limit;
        q.page = query.page;
        q.sort_by = abi::view(query.sort_by);
        q.sort_desc = query.sort_desc;
        q.timeout_seconds = query.timeout_seconds;

        falcon_search_results raw{};
        service_->search_one(service_->service_data, &raw_, &q, &raw);
        std::vector<SearchResult> out;
        if (raw.items) {
            out.reserve(raw.count);
            for (uint32_t i = 0; i < raw.count; ++i) out.push_back(result_from_abi(raw.items[i]));
        }
        service_->free_results(service_->service_data, &raw);
        return out;
    }

    bool is_available() override {
        if (!service_ || !service_->is_available) return false;
        return config_.enabled && service_->is_available(service_->service_data, &raw_);
    }

    int get_delay() const override { return config_.delay_ms; }

    double weight() const override { return config_.weight; }

    void set_config(SearchEngineConfig config) {
        config_ = std::move(config);
        raw_.enabled = config_.enabled;
    }

    const SearchEngineConfig& config() const { return config_; }

private:
    const falcon_search_service* service_ = nullptr;
    SearchEngineConfig config_;
    std::vector<falcon_kv> header_kv_;
    std::vector<falcon_kv> param_kv_;
    std::vector<falcon_kv> selector_kv_;
    falcon_search_engine_config raw_{};
};

} // namespace

// ============================================================================
// ResourceSearchManager
// ============================================================================

class ResourceSearchManager::Impl {
public:
    Impl() : service_(drives::PluginLoader::instance().resource_search()) {
        if (!service_) {
            FALCON_LOG_WARN_STREAM("资源搜索插件未加载，load_config 将返回 false");
        }
    }

    bool load_config(const std::string& config_file) {
        if (!service_ || !service_->load_config || !service_->free_engines) return false;
        falcon_search_engines raw{};
        if (!service_->load_config(service_->service_data, abi::view(config_file), &raw)) {
            return false;
        }

        providers_.clear();
        engine_configs_.clear();
        if (raw.items) {
            for (uint32_t i = 0; i < raw.count; ++i) {
                SearchEngineConfig config = engine_from_abi(raw.items[i]);
                engine_configs_[config.name] = config;
                if (config.enabled) {
                    providers_.push_back(std::make_shared<PluginSearchProvider>(
                        service_, std::move(config)));
                }
            }
        }
        service_->free_engines(service_->service_data, &raw);

        FALCON_LOG_INFO_STREAM("Loaded " << providers_.size() << " search engines");
        return true;
    }

    std::vector<std::shared_ptr<ISearchProvider>> providers_;
    std::map<std::string, SearchEngineConfig> engine_configs_;
    int global_delay_ms_ = 2000;
    int search_concurrency_ = 3;
    int request_timeout_seconds_ = 30;

private:
    const falcon_search_service* service_ = nullptr;
};

ResourceSearchManager::ResourceSearchManager()
    : p_impl(std::make_unique<Impl>()) {}

ResourceSearchManager::~ResourceSearchManager() = default;

void ResourceSearchManager::register_provider(std::unique_ptr<ISearchProvider> provider) {
    if (provider) {
        p_impl->providers_.push_back(
            std::shared_ptr<ISearchProvider>(std::move(provider)));
    }
}

bool ResourceSearchManager::load_config(const std::string& config_file) {
    return p_impl->load_config(config_file);
}

std::vector<SearchResult> ResourceSearchManager::search_all(const SearchQuery& query) {
    // 结果与产出引擎的权重成对携带：默认排序（置信度）按「置信度 × 权重」打分，
    // 权重因此参与多引擎合并排序（todo UI-FIND-001）
    std::vector<std::future<std::vector<SearchResult>>> futures;
    std::vector<double> weights;

    // 单站超时：调用方未指定时用 manager 的全局值（<=0 兜底 30 秒）
    SearchQuery effective_query = query;
    if (effective_query.timeout_seconds <= 0) {
        effective_query.timeout_seconds =
            p_impl->request_timeout_seconds_ > 0
                ? p_impl->request_timeout_seconds_ : 30;
    }

    // 整次搜索的墙钟上限与取消标志：超时/取消时保留已到结果，不再等待慢站。
    const bool has_deadline = query.overall_timeout_ms > 0;
    const auto deadline = std::chrono::steady_clock::now() +
        std::chrono::milliseconds(query.overall_timeout_ms > 0
                                      ? query.overall_timeout_ms : 0);
    auto remaining_ms = [&]() -> long long {
        if (!has_deadline) return -1;
        const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        return left > 0 ? left : 0;
    };
    auto stopped = [&]() {
        return (query.cancel && query.cancel->load(std::memory_order_relaxed)) ||
               (has_deadline && remaining_ms() == 0);
    };

    // 并发闸：同时最多 limit 个 provider 在途，其余排队等空位。
    // 槽位状态用 shared_ptr 持有，避免超时提前返回后仍在途的 provider
    // 回调访问已析构的栈变量。
    const int limit =
        p_impl->search_concurrency_ > 0 ? p_impl->search_concurrency_ : 1;
    struct SlotState {
        std::mutex mutex;
        std::condition_variable cv;
        int inflight = 0;
    };
    auto slots = std::make_shared<SlotState>();
    auto release_slot = [slots]() {
        std::lock_guard<std::mutex> lock(slots->mutex);
        --slots->inflight;
        slots->cv.notify_one();
    };

    for (auto& provider : p_impl->providers_) {
        if (stopped()) {
            if (query.failed_providers) {
                query.failed_providers->push_back("search cancelled or timed out");
            }
            break;
        }
        if (provider->is_available()) {
            {
                std::unique_lock<std::mutex> lock(slots->mutex);
                if (has_deadline) {
                    const auto ms = remaining_ms();
                    if (ms <= 0 ||
                        !slots->cv.wait_for(lock, std::chrono::milliseconds(ms),
                            [&slots, limit] { return slots->inflight < limit; })) {
                        break;
                    }
                } else {
                    slots->cv.wait(lock, [&slots, limit] {
                        return slots->inflight < limit;
                    });
                }
                ++slots->inflight;
            }
            std::future<std::vector<SearchResult>> future;
            auto provider_ptr = provider;
            auto provider_query = effective_query;
            provider_query.failed_providers = nullptr;
            try {
                future = std::async(
                    std::launch::async,
                    [provider_ptr, provider_query, release_slot]() {
                        // provider 抛异常也要归还并发槽位
                        struct SlotGuard {
                            decltype(release_slot) release;
                            ~SlotGuard() { release(); }
                        } guard{release_slot};
                        return provider_ptr->search(provider_query);
                    });
            } catch (const std::exception& e) {
                release_slot(); // 线程没能起来，归还槽位避免后续排队死等
                FALCON_LOG_ERROR_STREAM("Search dispatch failed: " << e.what());
                if (query.failed_providers) query.failed_providers->push_back(e.what());
                continue;
            }
            futures.push_back(std::move(future));
            weights.push_back(ranking_weight(provider->weight()));
            const int delay = provider->get_delay();
            if (delay > 0) {
                const auto wait_ms = has_deadline
                    ? std::min<long long>(delay, remaining_ms()) : delay;
                if (wait_ms > 0) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(wait_ms));
                }
            }
        }
    }

    // std::async 的 future 析构会阻塞等待在途任务：超时/取消时把剩余
    // future 交给后台回收线程，避免已超时搜索仍被最慢站点拖住。
    auto detach_pending = [&](std::size_t from) {
        if (from >= futures.size()) return;
        std::vector<std::future<std::vector<SearchResult>>> pending;
        pending.reserve(futures.size() - from);
        for (std::size_t j = from; j < futures.size(); ++j) {
            pending.push_back(std::move(futures[j]));
        }
        std::thread([pending = std::move(pending)]() mutable {
            for (auto& future : pending) {
                try { future.get(); } catch (...) {}
            }
        }).detach();
    };

    std::vector<std::pair<SearchResult, double>> collected;
    std::size_t consumed = 0;
    for (size_t i = 0; i < futures.size(); ++i) {
        if (query.cancel && query.cancel->load(std::memory_order_relaxed)) {
            if (query.failed_providers) {
                query.failed_providers->push_back("search cancelled");
            }
            detach_pending(i);
            break;
        }
        try {
            bool ready = true;
            if (has_deadline) {
                const auto ms = remaining_ms();
                ready = ms > 0 &&
                    futures[i].wait_for(std::chrono::milliseconds(ms)) ==
                        std::future_status::ready;
                if (!ready) {
                    if (query.failed_providers) {
                        query.failed_providers->push_back("provider timed out");
                    }
                    detach_pending(i);
                    break;
                }
            }
            consumed = i + 1;
            auto results = futures[i].get();
            for (auto& result : results) {
                collected.emplace_back(std::move(result), weights[i]);
            }
        } catch (const std::exception& e) {
            FALCON_LOG_ERROR_STREAM("Search error: " << e.what());
            if (query.failed_providers) query.failed_providers->push_back(e.what());
        }
    }
    detach_pending(consumed);

    std::unordered_set<std::string> seen_keys;
    std::vector<std::pair<SearchResult, double>> unique_results;
    for (auto& item : collected) {
        const std::string key =
            item.first.hash.empty() ? item.first.url : item.first.hash;
        if (seen_keys.insert(key).second) unique_results.push_back(std::move(item));
    }

    std::stable_sort(unique_results.begin(), unique_results.end(),
        [&](const std::pair<SearchResult, double>& a,
            const std::pair<SearchResult, double>& b) {
            const SearchResult& ra = a.first;
            const SearchResult& rb = b.first;
            if (query.sort_by == "size") {
                return query.sort_desc ? ra.size > rb.size : ra.size < rb.size;
            }
            if (query.sort_by == "seeds") {
                return query.sort_desc ? ra.seeds > rb.seeds : ra.seeds < rb.seeds;
            }
            if (query.sort_by == "date") {
                return query.sort_desc ? ra.publish_date > rb.publish_date
                                       : ra.publish_date < rb.publish_date;
            }
            // 权重 1.0 时分数退回置信度本身（与历史排序行为一致）
            return ra.confidence * a.second > rb.confidence * b.second;
        });

    std::vector<SearchResult> results;
    results.reserve(unique_results.size());
    for (auto& item : unique_results) {
        results.push_back(std::move(item.first));
    }
    if (results.size() > query.limit) results.resize(query.limit);
    return results;
}

std::vector<SearchResult> ResourceSearchManager::search_providers(
    const SearchQuery& query,
    const std::vector<std::string>& provider_names) {

    std::vector<SearchResult> results;
    for (auto& provider : p_impl->providers_) {
        if (std::find(provider_names.begin(), provider_names.end(),
                      provider->name()) != provider_names.end()) {
            auto provider_results = provider->search(query);
            results.insert(results.end(),
                std::make_move_iterator(provider_results.begin()),
                std::make_move_iterator(provider_results.end()));
        }
    }
    return results;
}

std::vector<std::string> ResourceSearchManager::get_providers() const {
    std::vector<std::string> names;
    for (const auto& provider : p_impl->providers_) names.push_back(provider->name());
    return names;
}

std::vector<std::string> ResourceSearchManager::get_suggestions(const std::string& keyword) {
    static const std::vector<std::string> common_suffixes = {
        " 1080p", " 720p", " 4K", " HDR", " BluRay", " WEB-DL",
        " HDTV", " x264", " x265", " 10bit", " movie", " series",
        " season", " complete", " subs", " english", " chinese"
    };
    std::vector<std::string> suggestions;
    for (const auto& suffix : common_suffixes) suggestions.push_back(keyword + suffix);
    return suggestions;
}

void ResourceSearchManager::set_global_delay(int delay_ms) {
    p_impl->global_delay_ms_ = delay_ms;
}

void ResourceSearchManager::set_search_concurrency(int concurrency) {
    p_impl->search_concurrency_ = concurrency > 0 ? concurrency : 1;
}

void ResourceSearchManager::set_request_timeout_seconds(int seconds) {
    p_impl->request_timeout_seconds_ = seconds > 0 ? seconds : 30;
}

void ResourceSearchManager::enable_provider(const std::string& name, bool enabled) {
    auto it = p_impl->engine_configs_.find(name);
    if (it != p_impl->engine_configs_.end()) it->second.enabled = enabled;
}

} // namespace search
} // namespace falcon
