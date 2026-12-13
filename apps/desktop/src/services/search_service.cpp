/**
 * @file search_service.cpp
 * @brief SearchService 实现（engines.json → ResourceSearchManager）
 * @author Falcon Team
 * @date 2026-09-28
 */

#include "search_service.hpp"

#include "search_engine_catalog.hpp"

#include <falcon/drives/resource_search.hpp>
#include <falcon/protocols/host_api.hpp>

#include <QFutureWatcher>
#include <QPointer>
#include <QtConcurrent/QtConcurrentRun>

#include <atomic>
#include <mutex>
#include <vector>

namespace falcon::desktop {

namespace {

constexpr size_t kDefaultLimit = 50;
std::mutex g_host_proxy_search_mutex;

/// DiscoveryPage 排序键 → manager sort_by（"" = 相关度，manager 回落
/// confidence 降序；"size"/"date"/"seeds" 为 manager 仅有的字段排序）
std::string sort_by_for_manager(const QString& sort)
{
    if (sort == QLatin1String("size")) {
        return "size";
    }
    if (sort == QLatin1String("date")) {
        return "date";
    }
    if (sort == QLatin1String("seeders")) {
        return "seeds";
    }
    return {};
}

quint64 size_unit_factor(const QString& unit)
{
    return unit == QLatin1String("gb") ? 1024ull * 1024 * 1024
                                       : 1024ull * 1024;
}

/// engines.json 的代理配置 → curl 代理 URL（未启用/未填完整返回空 = 直连）
std::string proxy_url_for(const CatalogGlobalSettings& settings)
{
    if (!settings.proxy_enabled || settings.proxy_host.empty()
        || settings.proxy_port <= 0) {
        return {};
    }
    return "http://" + settings.proxy_host + ":"
           + std::to_string(settings.proxy_port);
}

} // namespace

struct SearchService::Impl {
    std::atomic<bool> cancelled{false};
    std::atomic<quint64> search_seq{0};
};

namespace {

struct SearchWorkResult {
    QList<SearchResultItem> items;
    QString error;
};

template <typename State>
SearchWorkResult perform_search(const std::shared_ptr<State>& state,
                                quint64 seq, const QString& keyword,
                                const SearchOptions& options) {
    SearchWorkResult result;
    const auto fail = [&result](const QString& message) {
        result.error = message;
        return result;
    };
    if (state->cancelled.load() || seq != state->search_seq.load()) {
        return result;
    }

    SearchEngineCatalog catalog;
    if (!catalog.load() || !catalog.has_enabled()) {
        return fail(QObject::tr("未启用任何搜索引擎。请在设置页「资源搜索」组勾选启用，"
                                "或编辑 engines.json 添加引擎。"));
    }

    falcon::search::ResourceSearchManager manager;
    if (!manager.load_config(catalog.path())) {
        return fail(QObject::tr("engines.json 无法加载（格式无效），请修正后重试。"));
    }

    const CatalogGlobalSettings& global = catalog.global_settings();
    manager.set_search_concurrency(global.parallel_requests);
    manager.set_request_timeout_seconds(global.timeout_seconds);

    falcon::search::SearchQuery query;
    query.keyword = keyword.toStdString();
    query.sort_by = sort_by_for_manager(options.sort_by);
    const quint64 factor = size_unit_factor(options.size_unit);
    if (options.min_size > 0) {
        query.min_size = static_cast<size_t>(options.min_size * factor);
    }
    if (options.max_size > 0) {
        query.max_size = static_cast<size_t>(options.max_size * factor);
    }
    query.limit = options.max_results > 0
        ? static_cast<size_t>(options.max_results) : kDefaultLimit;

    std::vector<falcon::search::SearchResult> matches;
    {
        // The protocol host proxy is process-global; serialize its temporary override.
        std::lock_guard<std::mutex> proxy_lock(g_host_proxy_search_mutex);
        const std::string previous_proxy = falcon::protocols::host_http_proxy();
        struct ProxyRestore {
            std::string previous;
            ~ProxyRestore() { falcon::protocols::set_host_http_proxy(previous); }
        } proxy_restore{previous_proxy};
        falcon::protocols::set_host_http_proxy(proxy_url_for(global));
        matches = manager.search_all(query);
    }

    if (state->cancelled.load() || seq != state->search_seq.load()) {
        return result;
    }
    result.items.reserve(static_cast<int>(matches.size()));
    for (const auto& match : matches) {
        SearchResultItem item;
        item.title = QString::fromStdString(match.title);
        item.url = QString::fromStdString(match.url);
        item.size = match.size > 0
            ? SearchService::format_size(static_cast<quint64>(match.size))
            : QObject::tr("未知");
        item.source = QString::fromStdString(match.source);
        item.type = QString::fromStdString(match.type);
        item.date = QString::fromStdString(match.publish_date);
        item.seeders = match.seeds;
        item.leechers = match.peers;
        item.magnet_link = item.url.startsWith(QLatin1String("magnet:"))
            ? item.url : QString();
        result.items.append(std::move(item));
    }
    return result;
}

} // namespace

SearchService::SearchService(QObject* parent)
    : QObject(parent)
    , p_impl_(std::make_shared<Impl>()) {}

SearchService::~SearchService()
{
    p_impl_->cancelled.store(true);
    p_impl_->search_seq.fetch_add(1);
}

void SearchService::search(const QString& keyword, const SearchOptions& options,
                           SearchCallback callback)
{
    const QString trimmed = keyword.trimmed();
    if (trimmed.isEmpty()) {
        emit search_error(keyword, tr("关键词为空。"));
        return;
    }

    // 序号自增使全部在途旧结果作废（worker 完成时按 seq 不匹配丢弃）
    const quint64 seq = p_impl_->search_seq.fetch_add(1) + 1;
    p_impl_->cancelled.store(false);

    emit search_started(trimmed);

    const auto state = p_impl_;
    auto* watcher = new QFutureWatcher<SearchWorkResult>(this);
    connect(watcher, &QFutureWatcher<SearchWorkResult>::finished, this,
            [this, watcher, state, seq, trimmed, callback = std::move(callback)]() {
                const SearchWorkResult result = watcher->result();
                watcher->deleteLater();
                if (state->cancelled.load() || seq != state->search_seq.load()) {
                    return;
                }
                if (!result.error.isEmpty()) {
                    emit search_error(trimmed, result.error);
                    return;
                }
                const QPointer<SearchService> guard(this);
                emit search_finished(trimmed, result.items.size());
                if (guard && callback) {
                    callback(result.items);
                }
            });
    watcher->setFuture(QtConcurrent::run(
        [state, seq, trimmed, options]() {
            return perform_search(state, seq, trimmed, options);
        }));
}

void SearchService::cancel_search()
{
    p_impl_->cancelled.store(true);
}

QString SearchService::format_size(quint64 bytes)
{
    if (bytes >= 1024ull * 1024 * 1024) {
        return QString::number(bytes / (1024.0 * 1024 * 1024), 'f', 2) + " GB";
    }
    if (bytes >= 1024ull * 1024) {
        return QString::number(bytes / (1024.0 * 1024), 'f', 2) + " MB";
    }
    if (bytes >= 1024) {
        return QString::number(bytes / 1024.0, 'f', 2) + " KB";
    }
    return QString::number(bytes) + " B";
}

} // namespace falcon::desktop
