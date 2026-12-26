/**
 * @file segmented_puller.cpp
 * @brief V1 data-plane multi-source pick-one puller (P2SP-S3-001).
 *
 * S3-1 form per docs/design/p2sp-segmented-pull.md: probe & rank candidate
 * sources at task start, transfer through one connection from the best
 * source, switch to the next ranked source on failure (Range resume from the
 * current temp-file offset), and close with the mandatory whole-file sha256
 * terminal verification (§4 — the existing FileHasher chain, zero change).
 */

#include "pull_execution.hpp"
#include <falcon/resume_interval_contract.hpp>
#include <falcon/pull/segmented_puller.hpp>

#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/logger.hpp>
#include <falcon/output_committer.hpp>
#include <falcon/protocols/file_hash.hpp>
#include <falcon/pull/range_plan.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <numeric>
#include <thread>

#ifdef FALCON_USE_CURL
#include <curl/curl.h>
#endif

namespace falcon {
namespace protocols {

using pull_detail::to_lower_copy;
namespace {

/// Provider seam storage (mirror_source.hpp precedent: mutex-guarded
/// static; protocols never links the swarm client, the host registers).
std::mutex g_provider_mutex;
PullSourceProviderFn g_provider;

/// Bitmap persistence seam storage (S3-2, same shape as the provider seam).
std::mutex g_segment_store_mutex;
PullSegmentStore g_segment_store;

bool iequals_prefix(const std::string& url, const char* prefix) {
    const std::string p = to_lower_copy(prefix);
    if (url.size() < p.size()) return false;
    return to_lower_copy(url.substr(0, p.size())) == p;
}

bool is_hex_digit(char c) {
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
}

}  // namespace

void set_pull_source_provider(PullSourceProviderFn provider) {
    std::lock_guard<std::mutex> lock(g_provider_mutex);
    g_provider = std::move(provider);
}

PullSourceProviderFn pull_source_provider_snapshot() {
    std::lock_guard<std::mutex> lock(g_provider_mutex);
    return g_provider;
}

void set_pull_segment_store(PullSegmentStore store) {
    std::lock_guard<std::mutex> lock(g_segment_store_mutex);
    g_segment_store = std::move(store);
}

PullSegmentStore pull_segment_store_snapshot() {
    std::lock_guard<std::mutex> lock(g_segment_store_mutex);
    return g_segment_store;
}

SegmentedPuller::SegmentedPuller(Config config) : config_(config) {}

std::string SegmentedPuller::normalize_url_key(const std::string& url) {
    // Cut query/fragment first (announce plane filters them outright,
    // §16.1; this is the bottom-line equivalent), then lowercase.
    std::string base = url;
    const auto cut_at = [&](char c) {
        const auto pos = base.find(c);
        if (pos != std::string::npos) base.resize(pos);
    };
    cut_at('?');
    cut_at('#');
    return to_lower_copy(base);
}

bool SegmentedPuller::is_sha256_hex(const std::string& s) {
    if (s.size() != 64) return false;
    return std::all_of(s.begin(), s.end(), is_hex_digit);
}

// ---- P2SP-S3-3: live-pull registry + dynamic source joining (design §3) ----

std::mutex SegmentedPuller::registry_mutex_;
std::map<std::string, SegmentedPuller::ActivePull> SegmentedPuller::registry_;

SegmentedPuller::ActivePullRegistration::~ActivePullRegistration() {
    if (!active) unlist();
}

void SegmentedPuller::ActivePullRegistration::unlist() {
    if (!active) return;
    std::lock_guard<std::mutex> lock(registry_mutex_);
    registry_.erase(task_key);
    active = false;
}

bool SegmentedPuller::add_source(const std::string& task_key,
                                 PullSource source) {
    // Lock order: registry_mutex_ -> scheduler mutex. The puller teardown
    // only ever takes the registry mutex on its own (never while holding the
    // scheduler mutex), so this ordering cannot cycle.
    std::lock_guard<std::mutex> reg_lock(registry_mutex_);
    return add_source_locked(task_key, std::move(source));
}

std::size_t SegmentedPuller::running_source_count(const std::string& task_key) {
    std::lock_guard<std::mutex> reg_lock(registry_mutex_);
    const auto it = registry_.find(task_key);
    if (it == registry_.end()) return 0;
    ActivePull& pull = it->second;
    std::lock_guard<std::mutex> sched_lock(*pull.mutex);
    return pull.pool->size();
}

int SegmentedPuller::add_source_for_resource(const std::string& sha256_hex,
                                              PullSource source) {
    const std::string sha = to_lower_copy(sha256_hex);
    if (!is_sha256_hex(sha)) return 0;
    std::lock_guard<std::mutex> reg_lock(registry_mutex_);
    int accepted = 0;
    for (const auto& [key, pull] : registry_) {
        if (pull.sha256_hex != sha) continue;
        // Copy, not move: two tasks may pull the same resource at once and
        // each gets the same source (a moved-from url would inject an
        // empty-URL source into the second pool).
        if (add_source_locked(key, source)) ++accepted;
    }
    return accepted;
}

bool SegmentedPuller::add_source_locked(const std::string& task_key,
                                         PullSource source) {
    // Caller holds registry_mutex_ (recursive deadlock otherwise).
    const auto it = registry_.find(task_key);
    if (it == registry_.end()) return false;
    ActivePull& pull = it->second;
    std::lock_guard<std::mutex> sched_lock(*pull.mutex);
    if (pull.finished->load(std::memory_order_relaxed)) return false;
    // Dedup by normalized URL (§1.1/§3): a source already in the pool is a
    // benign no-op, not an error.
    const std::string key = normalize_url_key(source.url);
    for (const auto& s : *pull.pool) {
        if (normalize_url_key(s.url) == key) return false;
    }
    // Seed the EWMA at the current pool median (§3) so the source ranks
    // neutrally among established ones. The `trial` flag additionally gives
    // it one dispatch round ahead of the ranking (see try_claim): median
    // seeding alone ties it behind equal-scored sources, and a saturated
    // scheduler never reaches a tied-last source, so the join would never
    // be consumed.
    if (!pull.pool->empty()) {
        std::vector<double> scores;
        scores.reserve(pull.pool->size());
        for (const auto& s : *pull.pool) scores.push_back(s.ewma_bytes_per_s);
        const std::size_t mid = scores.size() / 2;
        std::nth_element(scores.begin(),
                          scores.begin() + static_cast<std::ptrdiff_t>(mid),
                          scores.end());
        source.ewma_bytes_per_s = scores[mid];
    } else {
        source.ewma_bytes_per_s = 0.0;
    }
    source.consecutive_failures = 0;
    source.ejected = false;
    source.trial = true;
    pull.pool->push_back(std::move(source));
    pull.in_flight->push_back(0);
    pull.runtime->emplace_back();
    pull.cv->notify_all();
    FALCON_LOG_INFO_STREAM("[pull] source joined mid-download: "
                           << pull.pool->back().origin << " (pool now "
                           << pull.pool->size() << ")");
    return true;
}

std::vector<PullSegmentRecord> SegmentedPuller::split_shards(
    Bytes total, Bytes shard_size) {
    std::vector<PullSegmentRecord> shards;
    if (total == 0) return shards;
    const Bytes size = shard_size > 0 ? shard_size : total;
    const RangePlan plan(total, size);
    shards.reserve(plan.ranges().size());
    for (const auto& range : plan.ranges()) {
        PullSegmentRecord rec;
        rec.offset = static_cast<std::uint64_t>(range.begin);
        rec.length = static_cast<std::uint64_t>(range.size());
        shards.push_back(std::move(rec));
    }
    return shards;
}

bool SegmentedPuller::bitmap_matches_plan(
    const std::vector<PullSegmentRecord>& rows, Bytes total, Bytes shard_size) {
    if (rows.empty() || shard_size == 0) return false;
    auto sorted = rows;
    std::sort(sorted.begin(), sorted.end(),
              [](const PullSegmentRecord& a, const PullSegmentRecord& b) {
                  return a.offset < b.offset;
              });
    Bytes cursor = 0;
    for (const auto& r : sorted) {
        const Bytes start = static_cast<Bytes>(r.offset);
        const Bytes len = static_cast<Bytes>(r.length);
        if (len == 0) return false;
        if (start % shard_size != 0) return false;
        if (start < cursor) return false;  // overlap
        if (start >= total) return false;
        const Bytes cell_len = std::min(shard_size, total - start);
        if (len != cell_len) return false;  // not a plan cell
        cursor = start + len;
    }
    return true;
}

double SegmentedPuller::ewma_update(double current, double sample,
                                    double alpha) {
    if (current == 0.0) return sample;  // first sample seeds directly
    return alpha * sample + (1.0 - alpha) * current;
}

std::vector<PullSource> SegmentedPuller::aggregate_sources(
    const std::string& task_url,
    const std::vector<std::string>& provider_urls) {
    std::vector<PullSource> pool;
    pool.reserve(provider_urls.size() + 1);

    // Task URL first (bootstrap source: today's behavior is the floor).
    if (!task_url.empty()) {
        PullSource src;
        src.kind = PullSource::Kind::TaskUrl;
        src.url = task_url;
        src.origin = "task";
        src.accept_ranges = true;
        pool.push_back(std::move(src));
    }

    // Provider URLs join the same pool with zero privilege (§10.4): same
    // candidate struct, same probe/scoring/ejection as the task URL. The
    // daemon has already applied the §10.5 filters (advertise/direct/own
    // node) and the by-sha256 expansion — pass through http/https only.
    for (const auto& url : provider_urls) {
        if (!iequals_prefix(url, "http://") && !iequals_prefix(url, "https://")) {
            continue;
        }
        PullSource src;
        src.kind = PullSource::Kind::SwarmNode;
        src.url = url;
        src.origin = url;
        src.accept_ranges = true;
        pool.push_back(std::move(src));
    }

    // Dedup by normalized key, keep first occurrence (task URL wins ties so
    // a mirror equal to the task URL does not double-probe the same server).
    std::vector<std::string> seen_keys;
    seen_keys.reserve(pool.size());
    std::vector<PullSource> deduped;
    deduped.reserve(pool.size());
    for (auto& src : pool) {
        const std::string key = normalize_url_key(src.url);
        if (std::find(seen_keys.begin(), seen_keys.end(), key) != seen_keys.end()) {
            continue;
        }
        seen_keys.push_back(key);
        deduped.push_back(std::move(src));
    }
    return deduped;
}

#ifdef FALCON_USE_CURL

namespace {

/// Probe scratch: bounded body sink.
struct ProbeSink {
    std::string data;
    std::size_t cap = 0;
    bool first_byte_seen = false;

    static size_t write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
        auto* sink = static_cast<ProbeSink*>(userdata);
        const size_t total = size * nmemb;
        sink->first_byte_seen = true;
        const size_t room =
            sink->cap > sink->data.size() ? sink->cap - sink->data.size() : 0;
        const size_t take = std::min(total, room);
        sink->data.append(ptr, take);
        if (sink->data.size() >= sink->cap) return 0;  // abort: probe window full
        return total;
    }
};

}  // namespace

double SegmentedPuller::probe_source(const std::string& url, bool* out_206) const {
    if (out_206) *out_206 = false;

    CURL* curl = curl_easy_init();
    if (!curl) return 0.0;

    ProbeSink sink;
    sink.cap = config_.probe_bytes;

    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, ProbeSink::write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    // Bounded probe window: first probe_bytes via a small Range request.
    // Servers ignoring Range (200 full body) hit the sink cap and abort —
    // still a valid speed sample, and the 206 flag records the Range-less
    // answer (design §2: Range-less is degraded, not ejected).
    // CURLOPT_RANGE is unit-less for HTTP: libcurl formats the header as
    // "Range: bytes=<value>" itself, so a leading "bytes=" lands doubled on
    // the wire and a non-zero start would be parsed back as 0.
    const std::string range = "0-" + std::to_string(config_.probe_bytes - 1);
    curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
    const long probe_timeout_s =
        std::max<long>(1, std::chrono::duration_cast<std::chrono::seconds>(
                              config_.probe_timeout).count());
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, probe_timeout_s);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, probe_timeout_s);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Falcon/0.1.0");

    const auto start_at = std::chrono::steady_clock::now();
    const CURLcode res = curl_easy_perform(curl);
    long response_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK && res != CURLE_ABORTED_BY_CALLBACK) {
        FALCON_LOG_DEBUG_STREAM("[pull] probe failed " << url << ": "
                                << curl_easy_strerror(res));
        return 0.0;
    }
    if (response_code != 200 && response_code != 206) {
        return 0.0;
    }
    if (out_206) *out_206 = (response_code == 206);
    if (sink.data.empty() || !sink.first_byte_seen) return 0.0;

    const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now() - start_at).count();
    if (elapsed_ms <= 0) {
        // Sub-millisecond loopback transfer: floor to 1ms so a fast
        // source never scores 0 (0 = probe failure in the ranking).
        return static_cast<double>(sink.data.size()) * 1000.0;
    }
    const double bps =
        static_cast<double>(sink.data.size()) * 1000.0 / static_cast<double>(elapsed_ms);
    FALCON_LOG_DEBUG_STREAM("[pull] probe " << url << ": " << sink.data.size()
                            << "B in " << elapsed_ms << "ms -> " << bps << " B/s"
                            << (response_code == 206 ? " (206)" : " (200)"));
    return bps;
}

void SegmentedPuller::probe_and_rank(std::vector<PullSource>& pool,
                                     const DownloadOptions& options) const {
    (void)options;
    for (auto& src : pool) {
        if (src.ejected) continue;
        bool got_206 = false;
        const double bps = probe_source(src.url, &got_206);
        if (bps == 0.0) {
            // Probe failure leaves the source scoreless (stable sort keeps
            // it in pool order at the tail; never picked while a probed
            // source exists) but does not eject: a failed probe is not a
            // failed transfer (§2 — probe failures fall back gracefully).
            continue;
        }
        if (!got_206) {
            // 200 full-body answer: server ignores Range. Transfers still
            // work; resume-by-Range is unavailable for this source (§2:
            // Range-less is not bad — degrade, don't eject).
            src.accept_ranges = false;
        }
        src.ewma_bytes_per_s = ewma_update(src.ewma_bytes_per_s, bps,
                                           config_.ewma_alpha);
    }
    // Rank descending by score; stable sort keeps pool order for ties and
    // keeps scoreless sources in pool order at the tail.
    std::stable_sort(pool.begin(), pool.end(),
                     [](const PullSource& a, const PullSource& b) {
                         return a.ewma_bytes_per_s > b.ewma_bytes_per_s;
                     });
}

#else  // !FALCON_USE_CURL

double SegmentedPuller::probe_source(const std::string&, bool*) const {
    return 0.0;
}

void SegmentedPuller::probe_and_rank(std::vector<PullSource>&,
                                     const DownloadOptions&) const {}

#endif  // FALCON_USE_CURL

namespace {

#ifdef FALCON_USE_CURL
/// Transfer write sink (plain function: curl varargs have no type safety).
struct PullWriteContext {
    std::ofstream* file = nullptr;
    TransferWriteBarrier* writes = nullptr;
    std::function<bool(std::size_t, const std::function<void()>&)> commit_payload;
};

size_t pull_write_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* context = static_cast<PullWriteContext*>(userdata);
    const size_t total = size * nmemb;
    bool wrote = false;
    const auto write = [&] {
        context->file->write(static_cast<const char*>(ptr),
                             static_cast<std::streamsize>(total));
        wrote = context->file->good();
    };
    if (context->commit_payload) {
        if (!context->commit_payload(total, write)) return 0;
    } else if (context->writes) {
        if (!context->writes->write(write)) return 0;
    } else {
        write();
    }
    return wrote ? total : 0;
}

/// Throttled progress pump (plain function; mirrors download_single's
/// 200ms window and accounting shape).
int pull_progress_cb(void* clientp, curl_off_t dltotal, curl_off_t dlnow,
                     curl_off_t /*ultotal*/, curl_off_t /*ulnow*/) {
    auto* data = static_cast<SegmentedPuller::PullProgress*>(clientp);
    if (data->cancelled && data->cancelled()) return 1;

    if (data->parameters && data->curl_handle) {
        auto rate = current_rate_limit(*data->parameters);
        const auto configured = data->parameters->options.speed_limit;
        if (configured > 0 && (rate == 0 || configured < rate)) rate = configured;
        if (rate != data->applied_rate) {
            curl_easy_setopt(static_cast<CURL*>(data->curl_handle),
                             CURLOPT_MAX_RECV_SPEED_LARGE,
                             static_cast<curl_off_t>(rate));
            data->applied_rate = rate;
        }
    }

    auto now = std::chrono::steady_clock::now();
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                             now - data->last_update).count();
    if (elapsed >= 200) {
        const Bytes current = data->start_offset + static_cast<Bytes>(dlnow);
        const Bytes total =
            dltotal > 0 ? data->start_offset + static_cast<Bytes>(dltotal) : 0;
        BytesPerSecond speed = 0;
        if (elapsed > 0) {
            const Bytes delta = current - data->last_bytes;
            speed = (delta * 1000) / static_cast<Bytes>(elapsed);
        }
        if (data->update_progress) data->update_progress(current, total, speed);
        data->last_update = now;
        data->last_bytes = current;
    }
    return 0;
}
#endif  // FALCON_USE_CURL

}  // namespace

void SegmentedPuller::download(DownloadTask::Ptr task, IEventListener* listener,
                               std::vector<PullSource> pool) const {
#ifdef FALCON_USE_CURL
    (void)listener;
    PullExecution execution;
    execution.legacy_task = std::move(task);
    execution.cancelled = [task = execution.legacy_task] {
        const auto state = task->status();
        return state == TaskStatus::Paused || state == TaskStatus::Cancelled ||
               state == TaskStatus::Completed || state == TaskStatus::Failed;
    };
    execution.paused = [task = execution.legacy_task] {
        return task->status() == TaskStatus::Paused;
    };
    execute(execution, std::move(pool));
#else
    (void)task;
    (void)listener;
    (void)pool;
    throw UnsupportedProtocolException(
        "Multi-source pull requires libcurl (FALCON_USE_CURL=ON)");
#endif
}

void SegmentedPuller::download_session(
    const TransferSessionParameters& parameters, TransferEventEmitter& events,
    TransferWriteBarrier& writes, const std::function<bool()>& cancelled,
    std::vector<PullSource> pool) const {
#ifdef FALCON_USE_CURL
    PullExecution execution;
    execution.parameters = parameters;
    execution.events = &events;
    execution.writes = &writes;
    execution.cancelled = cancelled;
    execution.paused = parameters.pause_requested_provider;
    execute(execution, std::move(pool));
#else
    (void)parameters;
    (void)events;
    (void)writes;
    (void)cancelled;
    (void)pool;
    throw UnsupportedProtocolException(
        "Multi-source pull requires libcurl (FALCON_USE_CURL=ON)");
#endif
}

void SegmentedPuller::execute(PullExecution& execution,
                              std::vector<PullSource> pool) const {
#ifdef FALCON_USE_CURL
    const auto& options = execution.options();
    const std::string sha256_hex =
        to_lower_copy(execution.file_info().expected_sha256);
    if (!is_sha256_hex(sha256_hex)) {
        throw NetworkException(
            "Multi-source pull requires a known whole-file sha256");
    }
    if (execution.cancelled && execution.cancelled()) return;
    probe_and_rank(pool, options);
    if (pool.empty()) {
        throw NetworkException("Multi-source pool is empty");
    }
    const Bytes total = execution.file_info().total_size;
    if (config_.shard_size > 0 &&
        total >= static_cast<Bytes>(config_.shard_size) && pool.size() >= 2) {
        FALCON_LOG_INFO_STREAM("HTTP execution task=" << execution.task_key() << " mode=shards");
        download_sharded(execution, std::move(pool), total, sha256_hex);
    } else {
        FALCON_LOG_INFO_STREAM("HTTP execution task=" << execution.task_key() << " mode=pick-one");
        download_pick_one(execution, std::move(pool), sha256_hex);
    }
#else
    (void)execution;
    (void)pool;
    throw UnsupportedProtocolException(
        "Multi-source pull requires libcurl (FALCON_USE_CURL=ON)");
#endif
}

void SegmentedPuller::download_pick_one(PullExecution& execution,
                                        std::vector<PullSource> pool,
                                        const std::string& sha256_hex) const {
#ifdef FALCON_USE_CURL
    const auto& options = execution.options();

    const std::string temp_path = execution.output_path() + ".falcon.tmp";

    std::string last_error;
    for (int attempt = 0; attempt < config_.max_transfer_attempts; ++attempt) {
        // Paused/Cancelled/terminal: existing silent-exit semantics
        // (download_single same shape — resume does not reset status).
        const auto attempt_status = execution.status();
        if (attempt_status == TaskStatus::Paused ||
            attempt_status == TaskStatus::Cancelled ||
            attempt_status == TaskStatus::Completed ||
            attempt_status == TaskStatus::Failed) {
            return;
        }

        // Pick the best non-ejected source; fail the task only when every
        // source is gone (§2: pool-wide exhaustion = task failure).
        const PullSource* chosen = nullptr;
        for (const auto& src : pool) {
            if (!src.ejected) {
                chosen = &src;
                break;
            }
        }
        if (!chosen) {
            throw NetworkException(last_error.empty()
                                       ? "All sources failed (multi-source pull)"
                                       : "All sources failed: " + last_error);
        }
        const std::string source_url = chosen->url;
        const std::string source_origin = chosen->origin;
        auto flow_lease = execution.acquire_flow(source_url);
        if (execution.has_flow_budget() && !flow_lease) {
            if (execution.cancelled && execution.cancelled()) return;
            throw NetworkException("Timed out waiting for a P2SP flow slot");
        }

        // Resume from the current temp-file byte offset (S3-1 policy,
        // design §4: no segment hashes exist; the bytes already on disk are
        // trusted as a byte prefix and the terminal whole-file sha256 is
        // the integrity authority — the same trust shape as download_single
        // resuming its temp file across sessions).
        Bytes start_offset = 0;
        if (options.resume_enabled) {
            std::ifstream test(temp_path, std::ios::binary | std::ios::ate);
            if (test.is_open()) {
                start_offset = static_cast<Bytes>(test.tellg());
                test.close();
            }
        }

        std::ofstream file;
        if (start_offset > 0) {
            file.open(temp_path, std::ios::binary | std::ios::app);
        } else {
            file.open(temp_path, std::ios::binary | std::ios::trunc);
        }
        if (!file.is_open()) {
            throw FileIOException("Failed to open file: " + temp_path);
        }

        CURL* curl = curl_easy_init();
        if (!curl) {
            throw NetworkException("Failed to initialize CURL");
        }

        // Progress reporting mirrors download_single's throttled callback
        // (200ms window, same accounting); the handler's helper is private
        // to its TU, so the puller carries its own copy of the shape.
        // Callbacks are plain functions (curl varargs have no type safety:
        // a mismatched callable passes a compiler check but crashes inside
        // perform — segfault lesson pinned by DualSource loopback test).
        PullProgress progress_data{
                        [&execution] {
                            return execution.cancelled && execution.cancelled();
                        },
                        [&execution](Bytes downloaded, Bytes total,
                                     BytesPerSecond speed) {
                            execution.update_progress(downloaded, total, speed);
                        },
                        execution.legacy_task ? nullptr : &execution.parameters,
                        curl,
                        execution.session_rate_limit(),
                        start_offset,
                        std::chrono::steady_clock::now(), start_offset};
        PullWriteContext write_context{
            &file, execution.writes,
            [&execution](std::size_t bytes, const std::function<void()>& commit) {
                return execution.commit_payload(bytes, commit);
            }};

        curl_easy_setopt(curl, CURLOPT_URL, source_url.c_str());
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, pull_write_cb);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &write_context);
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        // Stall watchdog identical to download_single: 1 B/s for
        // timeout_seconds aborts stalled transfers; slow-but-healthy ones
        // are never punished for total duration.
        if (options.timeout_seconds > 0) {
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
            curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                             static_cast<long>(options.timeout_seconds));
        }
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, pull_progress_cb);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &progress_data);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        if (!options.user_agent.empty()) {
            curl_easy_setopt(curl, CURLOPT_USERAGENT, options.user_agent.c_str());
        }
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);

        bool sent_range = false;
        if (start_offset > 0) {
            curl_easy_setopt(curl, CURLOPT_RESUME_FROM_LARGE,
                             static_cast<curl_off_t>(start_offset));
            sent_range = true;
        }

        const auto initial_rate_limit = execution.session_rate_limit();
        if (initial_rate_limit > 0) {
            curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                             static_cast<curl_off_t>(initial_rate_limit));
        }

        const CURLcode res = curl_easy_perform(curl);
        file.close();
        long response_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response_code);
        curl_easy_cleanup(curl);

        // Paused/Cancelled exit (the progress callback aborted the
        // transfer) — silent return, worker semantics unchanged.
        if (res == CURLE_ABORTED_BY_CALLBACK) {
            return;
        }

        if (res != CURLE_OK) {
            // Transfer failure: the chosen source takes a failure (§2);
            // the next attempt picks the next ranked source and resumes
            // from the current byte offset.
            last_error = std::string(curl_easy_strerror(res)) + " (source " +
                         source_origin + ")";
            FALCON_LOG_WARN_STREAM("[pull] transfer failed on " << source_origin
                                   << ": " << curl_easy_strerror(res)
                                   << " -> switching source");
        } else if (response_code >= 400) {
            last_error = "HTTP error: " + std::to_string(response_code) +
                         " (source " + source_origin + ")";
            for (auto& src : pool) {
                if (src.url == source_url) {
                    src.consecutive_failures = config_.source_failure_eject_threshold;
                    src.ejected = true;  // 4xx = URL-dead class, eject now (§2)
                    break;
                }
            }
        } else if (sent_range && response_code != 206) {
            // Server ignored the Range request (200 full body): appending
            // would silently corrupt the temp file. Existing strict
            // discipline (http_handler): reset the temp file and retry —
            // the wasted attempt is bounded and beats a corrupted output.
            // Not counted against the source: it served the whole file
            // correctly; only the resume request shape was rejected.
            last_error = "Server ignored Range request (200 instead of 206)";
            std::error_code resize_ec;
            std::filesystem::resize_file(temp_path, 0, resize_ec);
            if (resize_ec) {
                throw FileIOException(
                    "Failed to reset temp file after ignored Range: " + temp_path);
            }
        } else {
            const auto expected_size = execution.file_info().total_size > 0
                ? std::optional<std::uint64_t>(execution.file_info().total_size)
                : std::nullopt;
            const auto result = execution.verify(temp_path, expected_size,
                                                 sha256_hex);
            if (!result.complete || !result.verified) {
                // Zero-privilege nail (§6.3): wrong bytes from any source
                // fail the task; the half-finished file is never kept and
                // never announced (§4 red line).
                std::error_code rm_ec;
                std::filesystem::remove(temp_path, rm_ec);
                throw DownloadFailedException(
                    "Whole-file integrity check failed: " + result.error +
                    " (expected " + sha256_hex + ", got " +
                    result.calculated_digest + ")");
            }

            // Whole-file verification just passed: exactly one clean window
            // to observe cancel/pause before the commit window opens.
            falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::PrePublish);

            // Publication of a verified multi-source pull goes through the
            // attempt write barrier when this attempt owns one: pause/cancel
            // must be able to exclude a commit that has not started yet
            // (DLC-103d), while a commit already inside the barrier runs to
            // completion before pause_and_wait()/cancel_and_wait() return.
            // The legacy download() entry carries no barrier — commit inline.
            std::string publish_error;
            bool committed = false;
            falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::BeforeBarrier);
            const auto do_commit = [&] {
                falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::InsideBarrier);
                committed = OutputCommitter::commit(
                    temp_path, execution.output_path(), &publish_error);
            };
            if (execution.writes) {
                if (!execution.writes->write(do_commit)) {
                    return;  // barrier closed: refused — never publish, never complete
                }
            } else {
                do_commit();
            }
            if (!committed) {
                throw FileIOException(
                    "Failed to move downloaded file to destination: " + publish_error);
            }
            // Same shape as the native stream session: a cancel that arrived
            // while the commit was inside the barrier keeps the published
            // bytes but suppresses the completion notification.
            if (execution.cancelled && execution.cancelled()) return;
            std::error_code size_ec;
            const auto final_size =
                std::filesystem::file_size(execution.output_path(), size_ec);
            if (!size_ec) {
                execution.complete(final_size);
            } else {
                execution.complete(0);
            }
            return;
        }

        // Failure path: mark the source (unless already ejected above),
        // eject at the consecutive-failure threshold (§2).
        for (auto& src : pool) {
            if (src.url == source_url && !src.ejected) {
                ++src.consecutive_failures;
                if (src.consecutive_failures >=
                    config_.source_failure_eject_threshold) {
                    src.ejected = true;
                    FALCON_LOG_WARN_STREAM("[pull] source ejected: "
                                           << source_origin);
                }
                break;
            }
        }

        // Backoff between attempts (download_single shape, bounded by the
        // attempt budget; exponent clamped so the shift never overflows).
        if (attempt + 1 < config_.max_transfer_attempts) {
            if (execution.status() == TaskStatus::Paused ||
                execution.status() == TaskStatus::Cancelled) {
                return;
            }
            if (options.retry_delay_seconds > 0) {
                std::size_t backoff = options.retry_delay_seconds;
                backoff *= (std::size_t{1} << std::min(attempt, 15));
                std::this_thread::sleep_for(std::chrono::seconds(backoff));
            }
        }
    }

    throw NetworkException(last_error.empty()
                               ? "Multi-source pull failed"
                               : "Multi-source pull failed: " + last_error);
#else
    (void)execution;
    (void)pool;
    (void)sha256_hex;
#endif
}

}  // namespace protocols
}  // namespace falcon
