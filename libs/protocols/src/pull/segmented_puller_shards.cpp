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
                    // Assignable but just failed this shard: remember it as
                    // the sole-source last resort instead of never retrying.
                    if (fallback == kNone) fallback = idx;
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
                // Re-fetch the source under the lock: the pool is a vector and
                // a source that joined mid-download may have reallocated it,
                // which would dangle any reference taken before the session.
                PullSource& src = pool[claim.src];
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
