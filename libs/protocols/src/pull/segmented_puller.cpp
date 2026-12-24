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

namespace {

/// Provider seam storage (mirror_source.hpp precedent: mutex-guarded
/// static; protocols never links the swarm client, the host registers).
std::mutex g_provider_mutex;
PullSourceProviderFn g_provider;

/// Bitmap persistence seam storage (S3-2, same shape as the provider seam).
std::mutex g_segment_store_mutex;
PullSegmentStore g_segment_store;

std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string budget_host_key(const std::string& url) {
    const auto scheme = url.find("://");
    if (scheme == std::string::npos) return "unknown";
    const auto begin = scheme + 3;
    const auto end = url.find_first_of("/?#", begin);
    auto authority = url.substr(begin, end == std::string::npos
                                         ? std::string::npos : end - begin);
    const auto at = authority.rfind('@');
    if (at != std::string::npos) authority.erase(0, at + 1);
    return to_lower_copy(std::move(authority));
}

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

struct SegmentedPuller::PullExecution {
    DownloadTask::Ptr legacy_task;
    TransferSessionParameters parameters;
    TransferEventEmitter* events = nullptr;
    TransferWriteBarrier* writes = nullptr;
    std::function<bool()> cancelled;
    std::function<bool()> paused;

    const DownloadOptions& options() const {
        return legacy_task ? legacy_task->options() : parameters.options;
    }
    const FileInfo& file_info() const {
        return legacy_task ? legacy_task->file_info() : parameters.file_info;
    }
    const std::string& output_path() const {
        return legacy_task ? legacy_task->output_path() : parameters.output_path;
    }
    std::string task_key() const {
        return std::to_string(legacy_task ? legacy_task->id()
                                          : parameters.task.task_id);
    }
    TaskStatus status() const {
        if (legacy_task) return legacy_task->status();
        if (cancelled && cancelled()) {
            return paused && paused() ? TaskStatus::Paused : TaskStatus::Cancelled;
        }
        return TaskStatus::Downloading;
    }
    bool has_flow_budget() const {
        return !legacy_task && static_cast<bool>(parameters.flow_budget);
    }
    std::optional<DataFlowBudget::Lease> acquire_flow(
        const std::string& url) const {
        if (!has_flow_budget()) return std::nullopt;
        return parameters.flow_budget->acquire(
            parameters.task.node_id + ":" +
                std::to_string(parameters.task.task_id),
            budget_host_key(url), std::chrono::hours(24), cancelled,
            parameters.flow_weight);
    }
    bool commit_payload(std::size_t bytes,
                        const std::function<void()>& commit) const {
        std::optional<PendingWriteBudget::Reservation> reservation;
        if (!legacy_task && parameters.write_buffer_budget) {
            reservation = parameters.write_buffer_budget->reserve(
                bytes, std::chrono::hours(24), cancelled);
            if (!reservation) return false;
        }
        if (!legacy_task && parameters.bandwidth_budget &&
            !parameters.bandwidth_budget->consume(
                bytes, std::chrono::hours(24), cancelled)) {
            return false;
        }
        if (writes) return writes->write(commit);
        commit();
        return true;
    }
    BytesPerSecond session_rate_limit() const {
        if (legacy_task) return options().speed_limit;
        auto rate = current_rate_limit(parameters);
        if (options().speed_limit > 0 &&
            (rate == 0 || options().speed_limit < rate)) {
            rate = options().speed_limit;
        }
        return rate;
    }
    void update_progress(Bytes downloaded, Bytes total, BytesPerSecond speed) {
        if (legacy_task) {
            legacy_task->update_progress(downloaded, total, speed);
        } else if (events) {
            events->emit(TransferEventKind::Progress, downloaded, total, speed);
        }
    }
    FileIntegrityResult verify(const std::string& path,
                               std::optional<std::uint64_t> expected_size,
                               const std::string& digest) {
        if (!legacy_task && events && !digest.empty()) {
            VerificationInfo info;
            info.algorithm = "sha-256";
            info.expected_hash = digest;
            info.status = VerificationStatus::InProgress;
            events->emit(TransferEventKind::Verification,
                         expected_size.value_or(0), expected_size.value_or(0), 0,
                         {}, std::nullopt, std::nullopt, std::nullopt, info);
        }
        auto result = verify_download_integrity(
            legacy_task, path, expected_size, digest, HashAlgorithm::SHA256);
        if (!legacy_task && events) {
            if (digest.empty()) {
                events->emit(TransferEventKind::Verification);
            } else {
                VerificationInfo info;
                info.algorithm = "sha-256";
                info.expected_hash = digest;
                info.calculated_hash = result.calculated_digest;
                info.status = result.verified ? VerificationStatus::Passed
                                               : VerificationStatus::Failed;
                events->emit(TransferEventKind::Verification,
                             result.actual_size, result.actual_size, 0,
                             {}, std::nullopt, std::nullopt, std::nullopt, info);
            }
        }
        return result;
    }
    void complete(Bytes size) {
        if (legacy_task) {
            if (size > 0) {
                const auto total = file_info().total_size > 0
                    ? file_info().total_size : size;
                legacy_task->update_progress(size, total, 0);
            }
            legacy_task->set_status(TaskStatus::Completed);
            return;
        }
        if (!events) return;
        events->emit(TransferEventKind::OutputReady, size, size, 0, output_path());
        events->emit(TransferEventKind::Progress, size, size, 0);
        if (events->emit(TransferEventKind::Completed, size, size))
            (void)OutputCommitter::complete(output_path());
    }
};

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

#ifdef FALCON_USE_CURL
namespace {

/// Shard-session write sink: seek-positioned ofstream + abort latches +
/// shard-length guard. `left` caps the writes at exactly the requested
/// shard length: a server that over-serves (ignores the Range end) gets
/// its extra bytes consumed-but-discarded (curl keeps transferring), a
/// short body leaves `written < length` and the session classifies as a
/// transfer failure (§2).
struct ShardWriteCtx {
    SegmentStore* store;
    TransferWriteBarrier* writes = nullptr;
    std::function<bool(std::size_t, const std::function<void()>&)> commit_payload;
    Bytes offset = 0;
    SegmentedPuller::SessionScratch* scratch;
    std::atomic<bool>* bad_response;
    std::atomic<bool>* suppress;   // 3xx redirect-hop body: consume, don't write
    std::uint64_t left = 0;        // bytes still expected for this shard
    Bytes written = 0;
    std::exception_ptr write_error;
};

size_t shard_write_cb(void* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<ShardWriteCtx*>(userdata);
    const size_t total = size * nmemb;
    if (ctx->scratch->abort.load(std::memory_order_relaxed) ||
        ctx->bad_response->load(std::memory_order_relaxed)) {
        return 0;  // abort the transfer
    }
    if (ctx->suppress->load(std::memory_order_relaxed)) return total;
    const size_t take =
        static_cast<size_t>(std::min<std::uint64_t>(total, ctx->left));
    if (take > 0) {
        try {
            bool wrote = false;
            const auto write = [&] {
                ctx->store->write_at(ctx->offset + ctx->written, ptr, take);
                wrote = true;
            };
            if (ctx->commit_payload) {
                if (!ctx->commit_payload(take, write)) {
                    ctx->scratch->abort.store(true, std::memory_order_relaxed);
                    return 0;
                }
            } else if (ctx->writes) {
                if (!ctx->writes->write(write)) {
                    ctx->scratch->abort.store(true, std::memory_order_relaxed);
                    return 0;
                }
            } else {
                write();
            }
            if (!wrote) return 0;
        } catch (...) {
            ctx->write_error = std::current_exception();
            return 0;
        }
        ctx->written += take;
        ctx->left -= take;
        ctx->scratch->written.store(ctx->written, std::memory_order_relaxed);
    }
    return total;
}

/// Response-header latch (design §5: a 206 answer's Content-Range start
/// must equal the requested shard offset; anything else is a degraded
/// source, §2). Redirect-aware: every HTTP/ status line starts a fresh
/// verdict — 3xx hops suppress body delivery (intermediate bodies are not
/// shard bytes), the final response's verdict is what the write callback
/// sees by the time its body flows.
struct ShardHeaderCtx {
    std::atomic<bool>* bad_response;
    std::atomic<bool>* suppress;
    long* out_http_code;
    Bytes expected_start;
};

struct ShardRateCtx {
    CURL* curl = nullptr;
    std::function<bool()> cancelled;
    std::function<BytesPerSecond()> current_limit;
    BytesPerSecond applied_rate = 0;
};

int shard_progress_cb(void* userdata, curl_off_t, curl_off_t,
                      curl_off_t, curl_off_t) {
    auto* ctx = static_cast<ShardRateCtx*>(userdata);
    if (ctx->cancelled && ctx->cancelled()) return 1;
    const auto rate = ctx->current_limit ? ctx->current_limit() : 0;
    if (rate != ctx->applied_rate) {
        curl_easy_setopt(ctx->curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                         static_cast<curl_off_t>(rate));
        ctx->applied_rate = rate;
    }
    return 0;
}

size_t shard_header_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<ShardHeaderCtx*>(userdata);
    const size_t total = size * nmemb;
    const std::string line(ptr, total);
    if (line.rfind("HTTP/", 0) == 0) {
        // New response (redirect hop or final): reset the verdict. Only a
        // 206 to our single closed Range is a shard-shaped answer; anything
        // else latches before its first body byte (a 200 full body must
        // never touch the temp file — design §5 strict discipline).
        ctx->bad_response->store(false, std::memory_order_relaxed);
        long code = 0;
        const auto sp = line.find(' ');
        if (sp != std::string::npos) {
            code = std::strtol(line.c_str() + sp + 1, nullptr, 10);
        }
        ctx->suppress->store(code >= 300 && code < 400,
                             std::memory_order_relaxed);
        // 3xx hops only suppress their (non-shard) body — latching them
        // would abort the transfer mid-redirect and break the follow.
        if (code >= 300 && code < 400) {
            // suppress already set
        } else if (code != 206) {
            ctx->bad_response->store(true, std::memory_order_relaxed);
        }
        if (ctx->out_http_code) *ctx->out_http_code = code;
        return total;
    }
    std::string lower;
    lower.reserve(line.size());
    for (char c : line) {
        lower.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    if (lower.rfind("content-range", 0) == 0) {
        const auto colon = lower.find(':');
        bool bad = true;
        if (colon != std::string::npos) {
            const auto first_digit =
                lower.find_first_of("0123456789", colon + 1);
            if (first_digit != std::string::npos) {
                const Bytes start = static_cast<Bytes>(std::strtoull(
                    lower.c_str() + first_digit, nullptr, 10));
                bad = start != ctx->expected_start;
            }
        }
        if (bad) ctx->bad_response->store(true, std::memory_order_relaxed);
    }
    return total;
}

}  // namespace
#endif  // FALCON_USE_CURL

SegmentedPuller::SessionOutcome SegmentedPuller::run_shard_session(
    PullExecution& execution, const PullSource& source, Bytes offset,
    Bytes length, const std::string& temp_path,
    SegmentStore::PersistCompleted persist_completed,
    SessionScratch& scratch,
    Bytes speed_limit_per_conn, bool* out_fatal, long* out_http_code) const {
#ifdef FALCON_USE_CURL
    if (out_fatal) *out_fatal = false;
    if (out_http_code) *out_http_code = 0;

    auto flow_lease = execution.acquire_flow(source.url);
    if (execution.has_flow_budget() && !flow_lease) {
        return execution.cancelled && execution.cancelled()
            ? SessionOutcome::Aborted : SessionOutcome::Failed;
    }

    // One store owns the shard's positioned writer and enforces the commit
    // order: durable file data first, persistent range metadata second.
    std::unique_ptr<SegmentStore> segment_store;
    try {
        segment_store = std::make_unique<SegmentStore>(
            temp_path, std::move(persist_completed));
    } catch (...) {
        if (out_fatal) *out_fatal = true;
        return SessionOutcome::Failed;
    }

    std::atomic<bool> bad_response{false};
    std::atomic<bool> suppress{false};
    ShardWriteCtx wctx;
    wctx.store = segment_store.get();
    wctx.writes = execution.writes;
    wctx.commit_payload = [&execution](
        std::size_t bytes, const std::function<void()>& commit) {
        return execution.commit_payload(bytes, commit);
    };
    wctx.offset = offset;
    wctx.scratch = &scratch;
    wctx.bad_response = &bad_response;
    wctx.suppress = &suppress;
    wctx.left = static_cast<std::uint64_t>(length);
    ShardHeaderCtx hctx;
    hctx.bad_response = &bad_response;
    hctx.suppress = &suppress;
    hctx.out_http_code = out_http_code;
    hctx.expected_start = offset;

    CURL* curl = curl_easy_init();
    if (!curl) {
        return SessionOutcome::Failed;
    }

    curl_easy_setopt(curl, CURLOPT_URL, source.url.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, shard_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &wctx);
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, shard_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hctx);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    // CURLOPT_RANGE is unit-less for HTTP: libcurl itself formats the
    // header as "Range: bytes=<value>" (a leading "bytes=" in the value
    // goes on the wire doubled and every non-zero start parses as 0).
    const std::string range = std::to_string(offset) + "-" +
                              std::to_string(offset + length - 1);
    curl_easy_setopt(curl, CURLOPT_RANGE, range.c_str());
    // Stall watchdog identical to the pick-one path: <1 B/s for
    // timeout_seconds aborts stalled shards (design §2 row: shard timeout
    // = failure path; slow-but-healthy shards are never punished).
    const auto& options = execution.options();
    if (options.timeout_seconds > 0) {
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
        curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME,
                         static_cast<long>(options.timeout_seconds));
    }
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    ShardRateCtx rate_ctx;
    rate_ctx.curl = curl;
    rate_ctx.cancelled = execution.cancelled;
    rate_ctx.current_limit = [&execution, speed_limit_per_conn] {
        auto rate = execution.session_rate_limit();
        if (speed_limit_per_conn > 0 &&
            (rate == 0 || speed_limit_per_conn < rate)) {
            rate = speed_limit_per_conn;
        }
        return rate;
    };
    rate_ctx.applied_rate = rate_ctx.current_limit();
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, shard_progress_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &rate_ctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    if (!options.user_agent.empty()) {
        curl_easy_setopt(curl, CURLOPT_USERAGENT, options.user_agent.c_str());
    }
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    if (rate_ctx.applied_rate > 0) {
        curl_easy_setopt(curl, CURLOPT_MAX_RECV_SPEED_LARGE,
                         static_cast<curl_off_t>(rate_ctx.applied_rate));
    }

    const CURLcode res = curl_easy_perform(curl);
    long code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &code);
    curl_easy_cleanup(curl);
    if (out_http_code && *out_http_code == 0) *out_http_code = code;

    if (wctx.write_error) {
        if (out_fatal) *out_fatal = true;
        return SessionOutcome::Failed;
    }

    // The progress callback can abort curl as soon as it observes a
    // paused/cancelled task, which may happen before the 200ms monitor
    // flags this scratch. Treat cancellation itself as an orderly abort:
    // otherwise a fast pause is counted as a source failure and can fail
    // the whole pull with an uncaught exception on the worker thread.
    if (scratch.abort.load(std::memory_order_relaxed) ||
        (execution.cancelled && execution.cancelled())) {
        return SessionOutcome::Aborted;
    }
    if (res == CURLE_OK && code == 206 &&
        !bad_response.load(std::memory_order_relaxed)) {
        // Short body = connection-level failure (§2); full body = done.
        if (scratch.written.load(std::memory_order_relaxed) != length) {
            return SessionOutcome::Failed;
        }
        try {
            bool committed = false;
            const auto persist = [&] {
                committed = segment_store->commit_range(
                    offset, length, source.origin);
            };
            if (execution.writes) {
                if (!execution.writes->write(persist))
                    return SessionOutcome::Aborted;
            } else {
                persist();
            }
            if (!committed) {
                FALCON_LOG_WARN_STREAM(
                    "[pull] bitmap upsert failed for shard @" << offset);
            }
        } catch (...) {
            if (out_fatal) *out_fatal = true;
            return SessionOutcome::Failed;
        }
        return SessionOutcome::Done;
    }
    // URL-dead class (§2: 4xx ejects immediately) and 5xx transfer
    // failures outrank the degradation latch — a 404 that latched is a
    // dead source, not a merely Range-less one.
    if ((code >= 400 && code < 500 && code != 416) || code >= 500) {
        return SessionOutcome::Failed;
    }
    if (bad_response.load(std::memory_order_relaxed)) {
        return SessionOutcome::Degraded;  // non-206 / lying Content-Range (§2)
    }
    if (res == CURLE_OK) {
        // Clean flow, no bytes, wrong shape: 2xx-but-not-206 (Range
        // ignored) and 416 are the §2 degradation row ("200/416 etc.").
        return SessionOutcome::Degraded;
    }
    return SessionOutcome::Failed;  // curl error: connect drop / stall / RST
#else
    (void)execution;
    (void)source;
    (void)offset;
    (void)length;
    (void)temp_path;
    (void)persist_completed;
    (void)scratch;
    (void)speed_limit_per_conn;
    (void)out_fatal;
    (void)out_http_code;
    return SessionOutcome::Failed;
#endif
}

void SegmentedPuller::download_sharded(PullExecution& execution,
                                       std::vector<PullSource> pool,
                                       Bytes total,
                                       const std::string& sha256_hex) const {
#ifdef FALCON_USE_CURL
    const auto& options = execution.options();
    const std::string temp_path = execution.output_path() + ".falcon.tmp";
    const std::string task_key = execution.task_key();
    // Persisted rows identify bytes of a content version, not merely a task.
    // A same-sized replacement with a different digest must never inherit
    // completed shards from the prior representation.
    const std::string checkpoint_key = task_key + ":sha256:" + sha256_hex;
    // DLC-106c: prefer per-engine/session injected segment store; fall back to legacy global snapshot only when not injected.
    const PullSegmentStore store = [&]() -> PullSegmentStore {
        const auto& bs = execution.parameters.segment_bitmap_store;
        if (!bs.load_completed && !bs.upsert_completed && !bs.clear) {
            return pull_segment_store_snapshot();
        }
        PullSegmentStore ps;
        if (bs.load_completed) {
            ps.load_completed = [fn = bs.load_completed](const std::string& k) {
                std::vector<PullSegmentRecord> out;
                for (const auto& r : fn(k)) {
                    PullSegmentRecord row;
                    row.offset = r.offset;
                    row.length = r.length;
                    row.source = r.source;
                    out.push_back(std::move(row));
                }
                return out;
            };
        }
        if (bs.upsert_completed) {
            ps.upsert_completed = [fn = bs.upsert_completed](
                const std::string& k, const PullSegmentRecord& r) {
                SegmentRangeRecord rec;
                rec.offset = r.offset;
                rec.length = r.length;
                rec.source = r.source;
                return fn(k, rec);
            };
        }
        ps.clear = bs.clear;
        return ps;
    }();

    // ---- shared range plan (§1.3: 8 MiB fixed, tail = remainder) ----
    // RangePlan is the canonical partition also used by the single-source
    // segment downloader. Scheduler state below remains per range, but no
    // second component is allowed to invent different byte boundaries.
    const RangePlan range_plan(total, static_cast<Bytes>(config_.shard_size));
    struct ShardCell {
        Bytes offset = 0;
        Bytes length = 0;
        int state = 0;  // 0 pending / 1 in-flight / 2 done / 3 failed (scheduler-mutex guarded)
        int attempts = 0;           // guarded by sched mutex
        std::string last_source;    // guarded by sched mutex
    };
    std::vector<ShardCell> cells;
    cells.reserve(range_plan.ranges().size());  // ShardCell is non-movable
    for (const auto& range : range_plan.ranges()) {
        cells.emplace_back();
        cells.back().offset = range.begin;
        cells.back().length = range.size();
    }

    // ---- bitmap resume (§4): rows must exactly partition the current
    // size and the temp file must exist; anything else is discarded
    // wholesale (a size change never resumes across old shards) ----
    Bytes resumed_bytes = 0;
    bool resumed = false;
    if (store.load_completed) {
        std::vector<PullSegmentRecord> rows = store.load_completed(checkpoint_key);
        if (rows.empty() && store.clear) {
            store.clear(task_key);
        }
        if (!rows.empty()) {
            std::error_code ec;
            bool temp_ok = std::filesystem::is_regular_file(temp_path, ec) && !ec;
            std::uintmax_t temp_size = temp_ok ? std::filesystem::file_size(temp_path, ec) : 0;
            if (ec) temp_size = 0;

            // DLC-105c: re-reconcile - only canonical shard rows fully inside temp file length
            // enter candidate verified intervals; duplicates, out-of-range, beyond-disk and truncated rows merged and filtered by shared contract.
            std::vector<ByteInterval> verified_candidates;
            for (const auto& r : rows) {
                if (bitmap_matches_plan({r}, total,
                                        static_cast<Bytes>(config_.shard_size)) &&
                    temp_ok && r.length > 0 && r.offset <= temp_size &&
                    r.length <= temp_size - r.offset) {
                    verified_candidates.push_back(
                        {static_cast<Bytes>(r.offset),
                         static_cast<Bytes>(r.offset + r.length)});
                }
            }
            const auto cap = static_cast<Bytes>(temp_size < total ? temp_size : total);
            auto reconciled = reconcile_resume_intervals(
                total, cap, sha256_hex, sha256_hex, {}, verified_candidates);

            std::vector<bool> covered(cells.size(), false);
            Bytes reconciled_bytes = 0;
            size_t covered_count = 0;
            for (size_t ci = 0; ci < cells.size(); ++ci) {
                const Bytes cb = cells[ci].offset;
                const Bytes ce = cells[ci].offset + cells[ci].length;
                Bytes covered_part = 0;
                for (const auto& iv : reconciled.verified) {
                    const Bytes l = (std::max)(cb, iv.begin);
                    const Bytes r = (std::min)(ce, iv.end);
                    if (r > l) covered_part += (r - l);
                }
                if (covered_part == cells[ci].length) {
                    covered[ci] = true;
                    reconciled_bytes += cells[ci].length;
                    ++covered_count;
                }
            }

            // write reconciled bitmap back (deduped and invalid rows removed) so store matches disk.
            if (store.clear) store.clear(checkpoint_key);
            if (store.upsert_completed) {
                for (size_t ci = 0; ci < cells.size(); ++ci) {
                    if (!covered[ci]) continue;
                    std::string src = "reconciled";
                    for (const auto& r : rows) {
                        if (r.offset == cells[ci].offset) { src = r.source; break; }
                    }
                    PullSegmentRecord out_row;
                    out_row.offset = cells[ci].offset;
                    out_row.length = cells[ci].length;
                    out_row.source = std::move(src);
                    store.upsert_completed(checkpoint_key, out_row);
                }
            }

            for (size_t ci = 0; ci < cells.size(); ++ci) {
                if (covered[ci]) cells[ci].state = 2;
            }
            if (reconciled_bytes > 0) {
                resumed_bytes = reconciled_bytes;
                resumed = true;
                FALCON_LOG_INFO_STREAM("[pull] shard bitmap resume: "
                                       << covered_count << " completed shard(s)");
            } else {
                FALCON_LOG_INFO_STREAM(
                    "[pull] shard bitmap discarded (plan mismatch, missing "
                    "temp file, or temp file shorter than a completed range)");
            }
        }
    }
    if (!resumed) {
        // Fresh start: truncate. Seek-written shards make a leftover temp
        // from a previous (non-bitmap) attempt unusable as a byte prefix.
        std::ofstream creator(temp_path, std::ios::binary | std::ios::trunc);
        if (!creator.is_open()) {
            throw FileIOException("Failed to open file: " + temp_path);
        }
    }

    const auto all_done = [&cells]() {
        for (const auto& c : cells) {
            if (c.state != 2) return false;
        }
        return true;
    };
    if (all_done()) {
        // Fully resumed before dispatch — fall through to the terminal
        // verification below.
        resumed_bytes = total;
    }

    // ---- scheduler state (design §1.3 dispatch + §2 reassignment) ----
    std::mutex m;
    std::condition_variable cv;
    std::vector<int> in_flight(pool.size(), 0);
    std::vector<SourceRuntime> runtime(pool.size());
    std::atomic<Bytes> done_bytes{resumed_bytes};
    std::atomic<int> in_flight_count{0};
    std::atomic<bool> task_failed{false};
    std::atomic<bool> aborted{false};
    std::string fail_reason;      // guarded by m
    int degraded_sessions = 0;    // guarded by m
    // S3-3: true once the workers have joined (add_source refuses after this
    // — the frame is gone and its pointers must never be touched again).
    std::atomic<bool> finished{false};
    ActivePull active;
    active.mutex = &m;
    active.cv = &cv;
    active.pool = &pool;
    active.in_flight = &in_flight;
    active.runtime = &runtime;
    active.finished = &finished;
    active.task_key = task_key;
    active.sha256_hex = sha256_hex;
    ActivePullRegistration registration;
    {
        std::lock_guard<std::mutex> lock(registry_mutex_);
        registry_[task_key] = active;
        registration.task_key = task_key;
        registration.active = true;
    }

    // Live-session registry for the progress monitor (each worker
    // registers its scratch before the session and removes it after).
    std::mutex live_m;
    std::vector<SessionScratch*> live;

    struct Claim {
        static constexpr std::size_t none() noexcept {
            return static_cast<std::size_t>(-1);
        }
        std::size_t shard = none();
        std::size_t src = none();
        // Explicit constructors keep MSVC's local-class handling consistent
        // with GCC/Clang; the sentinel lives in the class instead of a local
        // constexpr that cannot be named by a non-static data initializer.
        Claim() = default;
        Claim(std::size_t shard_idx, std::size_t source_idx)
            : shard(shard_idx), src(source_idx) {}
        bool valid() const { return shard != none(); }
    };
    constexpr std::size_t kNone = Claim::none();

    const int per_source_cap = std::max(1, config_.per_source_concurrency);
    const int attempt_limit = std::max(1, config_.shard_attempt_limit);
    const int degraded_budget =
        static_cast<int>(pool.size()) * attempt_limit;

    auto try_claim = [&]() -> Claim {
        // Rank sources by current EWMA (stable sort: ties keep pool order;
        // §1.3 fastest-available-first).
        std::vector<std::size_t> order(pool.size());
        std::iota(order.begin(), order.end(), std::size_t{0});
        std::stable_sort(order.begin(), order.end(),
                         [&](std::size_t a, std::size_t b) {
                             // S3-3: trial (freshly joined, §3) sources lead
                             // the queue, so a mid-download join is consumed
                             // on the next dispatch round rather than
                             // starving behind equal-scored sources.
                             const bool at = pool[a].trial;
                             const bool bt = pool[b].trial;
                             if (at != bt) return at;
                             return pool[a].ewma_bytes_per_s >
                                    pool[b].ewma_bytes_per_s;
                         });
        for (std::size_t si = 0; si < cells.size(); ++si) {
            auto& c = cells[si];
            const int st = c.state;
            if (st == 1 || st == 2) continue;
            if (c.attempts >= attempt_limit) continue;
            std::size_t best = kNone;
            std::size_t fallback = kNone;  // assignable but just failed
            for (std::size_t idx : order) {
                PullSource& s = pool[idx];
                if (s.ejected) continue;
                // §2 degradation: a Range-less source holds at most one
                // shard connection (serial fetch), never ejected for it —
                // but a source that degraded past the attempt limit is
                // retired for this task (it demonstrably never serves a
                // shard-shaped answer; retrying is pure waste).
                if (runtime[idx].degraded_hits > attempt_limit) continue;
                const int cap = s.accept_ranges ? per_source_cap : 1;
                if (in_flight[idx] >= cap) continue;
                if (!c.last_source.empty() && s.origin == c.last_source) {
                    continue;
                }
                best = idx;
                break;
            }
            if (best == kNone) {
                best = fallback;  // sole-assignable last resort
            }
            if (best != kNone) return Claim{si, best};
        }
        return {};
    };

    auto try_revival = [&]() -> bool {
        std::size_t victim = kNone;
        auto oldest = std::chrono::steady_clock::time_point::max();
        for (std::size_t i = 0; i < pool.size(); ++i) {
            if (!pool[i].ejected || runtime[i].revived_once) continue;
            if (runtime[i].ejected_at < oldest) {
                oldest = runtime[i].ejected_at;
                victim = i;
            }
        }
        if (victim == kNone) return false;
        const auto rested = std::chrono::steady_clock::now() - oldest;
        if (rested < config_.source_revival_period) return false;
        pool[victim].ejected = false;
        pool[victim].consecutive_failures = 0;
        runtime[victim].revived_once = true;
        FALCON_LOG_WARN_STREAM("[pull] source revived for serial fallback: "
                               << pool[victim].origin);
        return true;
    };

    auto revival_possible = [&]() {
        for (std::size_t i = 0; i < pool.size(); ++i) {
            if (pool[i].ejected && !runtime[i].revived_once) return true;
        }
        return false;
    };

    auto worker_fn = [&]() {
        for (;;) {
            Claim claim;
            PullSource session_source;  // snapshot taken under the lock
            Bytes per_conn_limit = 0;
            {
                std::unique_lock<std::mutex> lock(m);
                for (;;) {
                    if (task_failed.load(std::memory_order_relaxed) ||
                        aborted.load(std::memory_order_relaxed)) {
                        return;
                    }
                    if (all_done()) {
                        cv.notify_all();
                        return;
                    }
                    claim = try_claim();
                    if (claim.valid()) break;
                    if (in_flight_count.load(std::memory_order_relaxed) == 0) {
                        // Nothing running and nothing claimable: every
                        // source is ejected (§2 serial fallback polls the
                        // revival clock) — or the budget is spent.
                        if (!try_revival()) {
                            if (!revival_possible()) {
                                task_failed.store(true,
                                                  std::memory_order_relaxed);
                                fail_reason =
                                    "no assignable source left for pending "
                                    "shards";
                                cv.notify_all();
                                return;
                            }
                            cv.wait_for(lock, std::chrono::milliseconds(200));
                            continue;  // revival clock still ticking
                        }
                        claim = try_claim();
                        if (claim.valid()) break;
                        cv.wait_for(lock, std::chrono::milliseconds(200));
                        continue;
                    }
                    cv.wait_for(lock, std::chrono::milliseconds(200));
                }
                cells[claim.shard].state = 1;
                in_flight[claim.src]++;
                in_flight_count.fetch_add(1, std::memory_order_relaxed);
                // One trial dispatch per joined source (§3): the flag is a
                // scheduling nudge only, spent on this claim.
                pool[claim.src].trial = false;
                // Snapshot the immutable fetch identity (url/origin/Range
                // support). The pool is append-only, so this is stable for the
                // session; the EWMA/failure fields of that source mutate
                // concurrently but are read/written as scalars elsewhere too
                // (existing practice: the scheduler ranks on pool[...].ewma).
                session_source = pool[claim.src];
                // §6 speed limit: the task-level cap is split evenly across
                // the active connections (download_segmented amortization
                // shape).
                const int active = in_flight_count.load(
                    std::memory_order_relaxed);
                if (options.speed_limit > 0) {
                    per_conn_limit =
                        options.speed_limit /
                        static_cast<Bytes>(std::max(1, active));
                }
            }

            PullSource& src = pool[claim.src];
            SessionScratch scratch;
            {
                std::lock_guard<std::mutex> lk(live_m);
                live.push_back(&scratch);
            }
            const auto session_start = std::chrono::steady_clock::now();
            bool fatal = false;
            long http_code = 0;
            SegmentStore::PersistCompleted persist_completed;
            if (store.upsert_completed) {
                persist_completed = [store, checkpoint_key](
                    const SegmentRangeRecord& range) {
                    PullSegmentRecord row;
                    row.offset = range.offset;
                    row.length = range.length;
                    row.source = range.source;
                    return store.upsert_completed(checkpoint_key, row);
                };
            }
            const SessionOutcome outcome = run_shard_session(
                execution, session_source, cells[claim.shard].offset,
                cells[claim.shard].length, temp_path,
                std::move(persist_completed), scratch,
                per_conn_limit, &fatal, &http_code);
            const auto session_ms = static_cast<double>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    std::chrono::steady_clock::now() - session_start)
                    .count());
            {
                std::lock_guard<std::mutex> lk(live_m);
                live.erase(std::find(live.begin(), live.end(), &scratch));
            }

            {
                std::lock_guard<std::mutex> lock(m);
                in_flight[claim.src]--;
                in_flight_count.fetch_sub(1, std::memory_order_relaxed);
                auto& c = cells[claim.shard];
                const auto now = std::chrono::steady_clock::now();
                if (outcome == SessionOutcome::Done) {
                    c.state = 2;
                    done_bytes.fetch_add(c.length, std::memory_order_relaxed);
                    // §1.3: the session average speed is the EWMA sample.
                    if (session_ms > 0.0) {
                        const double bps =
                            static_cast<double>(c.length) * 1000.0 / session_ms;
                        src.ewma_bytes_per_s = ewma_update(
                            src.ewma_bytes_per_s, bps, config_.ewma_alpha);
                    }
                    src.consecutive_failures = 0;
                } else if (outcome == SessionOutcome::Aborted) {
                    // Pause/cancel: the shard goes back to pending, nothing
                    // is counted (worker semantics shared with pick-one).
                    c.state = 0;
                } else if (outcome == SessionOutcome::Degraded) {
                    // §2: Range-less answer — shard attempt budget NOT
                    // consumed; the source is already capped at one
                    // connection (accept_ranges == false from the probe or
                    // this session). A shared budget bounds the pathological
                    // all-dishonest pool.
                    c.state = 0;
                    c.last_source = src.origin;
                    ++degraded_sessions;
                    ++runtime[claim.src].degraded_hits;
                    if (degraded_sessions > degraded_budget) {
                        task_failed.store(true, std::memory_order_relaxed);
                        fail_reason = "too many Range-degraded sessions";
                    }
                } else if (fatal) {
                    // Local filesystem failure: not a source problem — fail
                    // the task immediately (retries cannot help).
                    task_failed.store(true, std::memory_order_relaxed);
                    fail_reason = "temp file write failure: " + temp_path;
                } else {
                    c.state = 3;
                    c.attempts++;
                    c.last_source = src.origin;
                    if (http_code >= 400 && http_code < 500 && http_code != 416) {
                        // URL-dead class: eject immediately (§2).
                        if (!src.ejected) {
                            src.ejected = true;
                            runtime[claim.src].ejected_at = now;
                            FALCON_LOG_WARN_STREAM(
                                "[pull] source ejected (HTTP " << http_code
                                << "): " << src.origin);
                        }
                    } else {
                        ++src.consecutive_failures;
                        if (src.consecutive_failures >=
                            config_.source_failure_eject_threshold) {
                            src.ejected = true;
                            runtime[claim.src].ejected_at = now;
                            FALCON_LOG_WARN_STREAM(
                                "[pull] source ejected after "
                                << src.consecutive_failures
                                << " failures: " << src.origin);
                        }
                    }
                    if (c.attempts >= attempt_limit) {
                        task_failed.store(true, std::memory_order_relaxed);
                        fail_reason = "shard @" +
                                      std::to_string(c.offset) +
                                      " exhausted " +
                                      std::to_string(c.attempts) + " attempts";
                    }
                }
                cv.notify_all();
            }

        }
    };

    // Total connection cap: sources x per-source, bounded by the task's
    // existing max_connections gate (§1.3), and never more workers than
    // there are shards to pull.
    std::size_t remaining = 0;
    for (const auto& c : cells) {
        if (c.state != 2) ++remaining;
    }
    std::vector<std::thread> workers;
    if (remaining > 0) {
        const int by_pool =
            static_cast<int>(pool.size()) * per_source_cap;
        const int total_gate =
            options.max_connections > 0
                ? static_cast<int>(options.max_connections)
                : by_pool;
        int worker_count = std::min(total_gate, by_pool);
        worker_count = std::min(worker_count, static_cast<int>(remaining));
        worker_count = std::max(worker_count, 1);
        workers.reserve(static_cast<std::size_t>(worker_count));
        for (int i = 0; i < worker_count; ++i) {
            workers.emplace_back(worker_fn);
        }
    }

    // Progress monitor (§6: shard atomic counters → throttled task
    // progress) and the pause/cancel detector.
    std::atomic<bool> monitor_stop{false};
    std::thread monitor([&]() {
        auto last = std::chrono::steady_clock::now();
        Bytes last_bytes = resumed_bytes;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            if (monitor_stop.load(std::memory_order_relaxed)) return;
            Bytes sum = done_bytes.load(std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lk(live_m);
                for (const auto* s : live) {
                    sum += s->written.load(std::memory_order_relaxed);
                }
            }
            const auto st = execution.status();
            if (st == TaskStatus::Paused || st == TaskStatus::Cancelled ||
                st == TaskStatus::Completed || st == TaskStatus::Failed) {
                aborted.store(true, std::memory_order_relaxed);
                // SessionScratch lives on a worker's stack: it must be
                // flagged while live_m is still held. Copying the live
                // vector and writing after unlocking lets a session finish
                // and be destroyed in between, which both misses the abort
                // flag and writes through a dangling pointer.
                {
                    std::lock_guard<std::mutex> lk(live_m);
                    for (auto* s : live) {
                        s->abort.store(true, std::memory_order_relaxed);
                    }
                }
                std::lock_guard<std::mutex> lock(m);
                cv.notify_all();
                return;
            }
            const auto now = std::chrono::steady_clock::now();
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                now - last).count();
            if (ms >= 200) {
                BytesPerSecond speed = 0;
                if (ms > 0 && sum >= last_bytes) {
                    speed = ((sum - last_bytes) * 1000) /
                            static_cast<Bytes>(ms);
                }
                execution.update_progress(sum, total, speed);
                last = now;
                last_bytes = sum;
            }
        }
    });

    for (auto& w : workers) w.join();
    // Workers are gone: a late add_source must not touch this frame again
    // (the registration dtor below unlinks it; this closes the race window
    // between the last join and that unlink).
    finished.store(true, std::memory_order_relaxed);
    monitor_stop.store(true, std::memory_order_relaxed);
    if (monitor.joinable()) monitor.join();
    // Unlink under the scheduler mutex before the terminal verification
    // below: a finished pull already refuses sources, but until it is
    // unlinked it still sits in the registry and `add_source_for_resource`
    // counts it as accepted. The verification hashing a 64 MiB result then
    // turns "joined every matching pull" into "joined every pull still
    // running" -- a wall-clock dependent outcome.
    {
        std::lock_guard<std::mutex> lock(m);
        registration.unlist();
    }

    if (task_failed.load(std::memory_order_relaxed)) {
        std::lock_guard<std::mutex> lock(m);
        // §2: the bitmap is kept (resumable) -- the task can resume from it.
        throw NetworkException("Sharded pull failed: " +
                               (fail_reason.empty() ? std::string("unknown")
                                                    : fail_reason));
    }
    if (aborted.load(std::memory_order_relaxed)) {
        // Silent return on the S3-1 shape. Paused keeps the bitmap (§6:
        // pause = abort every connection + persist the bitmap); every other
        // externally-terminal status (cancel et al.) retires it.
        const auto st = execution.status();
        if (st != TaskStatus::Paused && store.clear) {
            store.clear(checkpoint_key);
        }
        return;
    }
    if (!all_done()) {
        throw NetworkException("Sharded pull ended with pending shards");
    }

    // ---- terminal verification (§4: mandatory whole-file sha256) ----
    const auto result = execution.verify(
        temp_path, static_cast<std::uint64_t>(total), sha256_hex);
    if (!result.complete || !result.verified) {
        // Zero-privilege nail (§6.3): wrong bytes from any source fail the
        // task; the half-finished file is never kept and never announced,
        // and its bitmap is retired with it.
        std::error_code rm_ec;
        std::filesystem::remove(temp_path, rm_ec);
        if (store.clear) store.clear(checkpoint_key);
        throw DownloadFailedException(
            "Whole-file integrity check failed: " + result.error +
            " (expected " + sha256_hex + ", got " +
            result.calculated_digest + ")");
    }

    // Whole-file verification just passed: exactly one clean window to
    // observe pause/cancel before the commit window opens (the monitor
    // flagged the abort a moment earlier, so this check is authoritative).
    falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::PrePublish);
    if (execution.cancelled && execution.cancelled()) {
        // Pause/cancel that arrived while the terminal verification was
        // still hashing: the bitmap and the temp file stay (§6 pause
        // semantics; §6.3 keeps the half-finished file only behind the
        // resume path) — but no publish, no completion announcement.
        return;
    }
    std::string publish_error;
    bool committed = false;
    falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::BeforeBarrier);
    const auto do_commit = [&] {
        falcon::detail::visit_publish_test_point(falcon::detail::PublishTestPoint::InsideBarrier);
        committed = OutputCommitter::commit(temp_path, execution.output_path(), &publish_error);
    };
    if (execution.writes) {
        // Session path: the final commit runs inside the attempt write
        // barrier — pause_and_wait()/cancel_and_wait() close the barrier
        // first and then wait out any in-flight commit, so a pause that
        // lands before this window refuses the publish outright, and one
        // that lands while the commit is running cannot return before
        // the move finishes (same shape as the native stream session).
        if (!execution.writes->write(do_commit)) {
            return;  // barrier closed: refused — never publish, never complete
        }
    } else {
        do_commit();  // legacy DownloadTask path keeps inline semantics
    }
    if (!committed) {
        throw FileIOException(
            "Failed to move downloaded file to destination: " + publish_error);
    }
    // A cancel that arrived while the commit was inside the barrier keeps
    // the published bytes but suppresses the completion notification.
    if (execution.cancelled && execution.cancelled()) return;
    std::error_code size_ec;
    const auto final_size =
        std::filesystem::file_size(execution.output_path(), size_ec);
    if (!size_ec) {
        execution.complete(final_size);
    } else {
        execution.complete(total);
    }
    if (store.clear) store.clear(checkpoint_key);
#else
    (void)execution;
    (void)pool;
    (void)total;
    (void)sha256_hex;
    throw UnsupportedProtocolException(
        "Multi-source pull requires libcurl (FALCON_USE_CURL=ON)");
#endif
}

}  // namespace protocols
}  // namespace falcon
