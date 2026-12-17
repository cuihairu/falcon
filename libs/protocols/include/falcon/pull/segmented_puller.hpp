#pragma once

#include <falcon/segment_store.hpp>

// ============================================================================
// SegmentedPuller — V1 data-plane multi-source pick-one puller (P2SP-S3-001)
//
// Design of record: docs/design/p2sp-segmented-pull.md (S3-1 form). This is
// the parallel class next to SegmentDownloader / download_single, not a
// replacement: the multi-source gate in HttpHandler::download engages only
// when the task carries a known whole-file sha256 AND the source provider
// seam yields a pool of >= 2 distinct sources AND the size is known. Every
// other task takes the existing single-source path byte-for-byte (design §7
// zero-regression iron rule).
//
// S3-1 semantics (single connection, no segmentation yet):
//   - Aggregate: task URL + provider URLs (node sources already expanded to
//     http://<addr>/by-sha256/<hex>, mirrors passed through) into one
//     deduped pool. Swarm sources carry zero privilege (§10.4): same
//     candidate struct, same scoring, same ejection fate as mirrors.
//   - Probe & rank: one bounded small Range GET per source; the measured
//     bytes/s (including connect + first byte) seeds the EWMA score; rank
//     descending, failed probes last.
//   - Pull: single connection from the best source. On connection failure /
//     stall timeout / mid-transfer disconnect the source takes a failure,
//     and the next attempt resumes from the current temp-file byte offset
//     on the next ranked source (Range resume; no segment hashes exist in
//     S3-1 — the terminal whole-file sha256 is the integrity authority,
//     design §4). A source is ejected after `source_failure_eject_threshold`
//     consecutive failures; HTTP 4xx ejects immediately (URL-dead class).
//   - Terminal verification (mandatory, design §4): FileHasher::
//     verify_streaming over the whole temp file against the known sha256;
//     mismatch deletes the temp file and fails the task (zero-privilege
//     nail: a source serving wrong bytes fails the task, same fate as a bad
//     mirror). Success renames temp -> output and completes the task with
//     the same shape as download_single.
//   - A server answering 200 to a resume Range request is treated with the
//     existing strict discipline (http_handler "Range ignored" rule): reset
//     the temp file and retry fresh — never append a full body onto a
//     partial prefix.
// ============================================================================

#include <falcon/download_options.hpp>
#include <falcon/download_task.hpp>
#include <falcon/transfer_session.hpp>
#include <falcon/types.hpp>

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

class IEventListener;

namespace protocols {

/// External pull-source provider seam (P2SP §10.4 query injection).
///
/// The daemon registers a callback that queries the rendezvous service by
/// whole-file sha256 and returns candidate fetch URLs: node sources expanded
/// to `http://<addr>/by-sha256/<hex>` (§10.3 mapping), url (mirror) sources
/// passed through as-is. The §10.5 filters (advertise present, addr well
/// formed, direct == true, own node skipped) belong to the host side — the
/// protocols layer stays swarm-agnostic (dependency direction: protocols
/// never links the swarm client).
///
/// With no provider registered the aggregation yields a pool that contains
/// only the task URL, the multi-source gate never engages, and every task
/// keeps today's behavior exactly (§11 degradation iron rule: swarm is an
/// enhancement, not a dependency).
///
/// Thread safety: setter and snapshot may run concurrently (mutex-guarded
/// static). The callback runs on the download worker thread; the host side
/// must make it thread-safe.
using PullSourceProviderFn =
    std::function<std::vector<std::string>(const std::string& sha256_hex)>;

/// Register (or clear with nullptr) the pull-source provider.
void set_pull_source_provider(PullSourceProviderFn provider);

/// Snapshot the current provider; an empty function when none registered.
PullSourceProviderFn pull_source_provider_snapshot();

/// One persisted shard row (P2SP-S3-2 bitmap, design p2sp-segmented-pull.md
/// §4): a completed [offset, offset+length) region. Only completed shards
/// are persisted — in-flight work is re-pulled on resume (§4 note).
struct PullSegmentRecord {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    /// Origin of the source that last wrote this shard (diagnostics only,
    /// never a scheduling input — §1.2).
    std::string source;
};

/// Bitmap persistence seam (P2SP-S3-2, design §4). The host registers a
/// store (daemon: TaskStorage-backed `pull_segments` table; tests: in-memory
/// fakes). All callbacks run on puller worker threads and must be
/// thread-safe. With no store registered the pull is fully in-memory (a
/// pause/resume re-pulls from scratch — the multi-source path only engages
/// where the provider seam is registered, which in practice is the daemon).
struct PullSegmentStore {
    /// Completed rows for a task key (empty = no resume data).
    std::function<std::vector<PullSegmentRecord>(const std::string& task_key)>
        load_completed;
    /// Persist one completed shard row (best-effort: a false return is
    /// logged and the pull continues — the terminal sha256 stays the
    /// integrity authority).
    std::function<bool(const std::string& task_key, const PullSegmentRecord&)>
        upsert_completed;
    /// Drop every row for the task key.
    std::function<bool(const std::string& task_key)> clear;
};

/// Register (or clear with {}) the pull-segment bitmap store.
void set_pull_segment_store(PullSegmentStore store);

/// Snapshot the current store; an all-empty struct when none registered.
PullSegmentStore pull_segment_store_snapshot();

/// One candidate source in a multi-source pull pool (design §1.2).
struct PullSource {
    enum class Kind { TaskUrl, SwarmNode, MirrorUrl };

    Kind kind = Kind::TaskUrl;
    /// Normalized fetch URL (node sources already in by-sha256 form).
    std::string url;
    /// Traceability: "task", node origin, or announce url (log/ejection
    /// display only — never a scheduling input).
    std::string origin;
    /// Node sources are always true (§10.3 data service); mirror truth comes
    /// from announce metadata when available.
    bool accept_ranges = true;
    /// S3-3: freshly joined sources (design §3 dynamic joining) are given one
    /// trial dispatch at the head of the shard queue, independent of EWMA
    /// rank. Purely a scheduling flag — never a scoring input; the session
    /// result feeds EWMA like any other source.
    bool trial = false;
    // ---- runtime scoring (EWMA, design §1.2/§1.3) ----
    double ewma_bytes_per_s = 0.0;
    int consecutive_failures = 0;
    /// Slow/bad-source ejection; affects this task only, never a global
    /// blacklist (§1.3).
    bool ejected = false;
};

/// S3-1 multi-source pick-one puller (single connection to the best source).
class SegmentedPuller {
public:
    struct Config {
        /// Per-source probe budget; bounds both connect and total probe.
        std::chrono::milliseconds probe_timeout{3000};
        /// Probe reads at most this many bytes (first Range window;
        /// design §1.3 "first 256KB average speed" sample).
        std::size_t probe_bytes = 256 * 1024;
        /// EWMA smoothing factor (design §1.2: alpha = 0.3).
        double ewma_alpha = 0.3;
        /// Consecutive transfer failures before a source is ejected (§2).
        int source_failure_eject_threshold = 2;
        /// Whole-pull transfer attempt budget (§2: single-segment retry cap
        /// of 5; the S3-1 whole file is the one segment). Exhaustion fails
        /// the task with the existing NetworkException semantics.
        int max_transfer_attempts = 5;
        // ---- S3-2 sharded form (design §0/§1.3/§2) ----
        /// Shard size: 8 MiB fixed with tail = remainder; files smaller than
        /// this stay on the S3-1 pick-one path (§0 boundary — the pinned
        /// S3-2 value; configurability arrives with S3-3).
        std::size_t shard_size = 8 * 1024 * 1024;
        /// Concurrent shard sessions per source (§1.3
        /// `pull.per_source_concurrency`). Sources that answered 200 to a
        /// Range (accept_ranges == false) are capped at 1 regardless (§2
        /// degraded form).
        int per_source_concurrency = 2;
        /// Per-shard attempt budget (§2: a shard tried this many times
        /// fails the task with existing NetworkException semantics; the
        /// bitmap is kept so the task can resume).
        int shard_attempt_limit = 5;
        /// How long an ejected source must rest before one revival retry
        /// (§1.3 observation period; the serial fallback of §2 polls
        /// ejected sources on this clock).
        std::chrono::milliseconds source_revival_period{120000};
    };

    SegmentedPuller() : SegmentedPuller(Config{}) {}
    explicit SegmentedPuller(Config config);

    /// Transfer-progress scratch shared with the plain C callbacks (public:
    /// the anonymous-namespace callbacks in the TU reference the type).
    struct PullProgress {
        std::function<bool()> cancelled;
        std::function<void(Bytes, Bytes, BytesPerSecond)> update_progress;
        const TransferSessionParameters* parameters = nullptr;
        void* curl_handle = nullptr;
        BytesPerSecond applied_rate = 0;
        Bytes start_offset;
        std::chrono::steady_clock::time_point last_update;
        Bytes last_bytes;
    };

    /// S3-2 live per-session scratch for progress aggregation and abort
    /// (worker-thread owned; the monitor sums the live counters). Public:
    /// the anonymous-namespace curl callbacks in the TU reference the type
    /// (same reason as PullProgress).
    struct SessionScratch {
        std::atomic<Bytes> written{0};
        std::atomic<bool> abort{false};
    };

    // ---- pure helpers (unit-testable, zero network) ----

    /// Dedup key: lowercased scheme://authority/path with query/fragment
    /// stripped (design §1.1: announce plane filters query/fragment outright;
    /// this is the bottom-line equivalent on the pull side). Returns the
    /// input lowercased when no "://" is present.
    static std::string normalize_url_key(const std::string& url);

    /// Merge the task URL (first candidate, Kind::TaskUrl) with provider
    /// URLs (Kind::SwarmNode — the daemon has already applied the §10.5
    /// filters and the by-sha256 expansion; origin = the URL itself) into a
    /// deduped pool in pool order. Dedup key = normalize_url_key.
    static std::vector<PullSource> aggregate_sources(
        const std::string& task_url,
        const std::vector<std::string>& provider_urls);

    /// EWMA update: the first sample seeds directly, later samples follow
    /// ema = alpha * x + (1 - alpha) * ema.
    static double ewma_update(double current, double sample, double alpha);

    /// True when the string is exactly 64 hex digits (either case accepted;
    /// callers normalize to lowercase before use).
    static bool is_sha256_hex(const std::string& s);

    /// Split [0, total) into fixed-size shards with tail = remainder
    /// (design §1.3). total == 0 or shard_size == 0 yields a single shard
    /// covering [0, total) (degenerate plans are never dispatched — the
    /// caller gates on total >= shard_size and shard_size > 0).
    static std::vector<PullSegmentRecord> split_shards(Bytes total,
                                                       Bytes shard_size);

    /// True when rows are plan-conformant completed shards for a resource
    /// of `total` bytes pulled with `shard_size` shards: every row starts at
    /// a shard boundary (offset multiple of shard_size), its length equals
    /// that cell's length (shard_size, tail on the last), no two rows
    /// overlap, and everything stays inside [0, total). Gaps are pending
    /// shards — completion is sparse under concurrent dispatch, so this is
    /// not a full partition check. This is the resume-side bitmap
    /// validation (§4: a bitmap that does not fit the current plan is
    /// discarded wholesale — a size change must never resume across old
    /// shards; wrong bytes that slip through a coincidental shape change
    /// are caught by the mandatory terminal sha256).
    static bool bitmap_matches_plan(const std::vector<PullSegmentRecord>& rows,
                                    Bytes total, Bytes shard_size);

    // ---- network stages ----

    /// Probe every source with one bounded small Range GET and rank the
    /// pool in place: ewma seeded with the measured bytes/s (0.0 on any
    /// failure), then stable-sorted descending by ewma so failed probes
    /// keep their pool order at the tail. Records 206-vs-200 in
    /// accept_ranges (a 200 answer marks the source Range-less, not bad —
    /// design §2).
    void probe_and_rank(std::vector<PullSource>& pool,
                        const DownloadOptions& options) const;

    /// Run the pull: probe/rank the pool, then transfer. Two forms:
    ///   - S3-2 sharded (design §1.3): when total size >= shard_size and the
    ///     pool holds >= 2 sources, the file is split into 8 MiB shards
    ///     pulled concurrently (per-source cap 2, total capped by
    ///     options.max_connections), completed shards are seek-written into
    ///     the temp file and upserted into the bitmap store; on resume the
    ///     bitmap skips completed shards (rows that do not fit the current
    ///     shard plan are discarded wholesale). Shard failures reassign to other
    ///     sources (§2); a shard exhausting its attempt budget fails the
    ///     task (bitmap kept); a pause returns silently (bitmap kept); a
    ///     cancel clears the bitmap; completion runs the mandatory
    ///     whole-file sha256 verification and publishes like download_single.
    ///   - S3-1 pick-one (unchanged): anything smaller / single-source.
    ///
    /// Paused/Cancelled tasks return silently at the existing checkpoints
    /// (worker-thread semantics shared with download_single).
    ///
    /// Throws (task -> Failed via the worker catch):
    ///   - NetworkException: shard attempt budget exhausted / no source
    ///     left / transfer budget exhausted (S3-1 form)
    ///   - DownloadFailedException: terminal sha256 mismatch (temp deleted)
    ///   - FileIOException: temp file open/publish failures
    void download(DownloadTask::Ptr task, IEventListener* listener,
                  std::vector<PullSource> pool) const;

    /// TransferSession entry. This shares the same source planner, shard
    /// scheduler and bitmap store as the legacy entry while reporting only
    /// through session events and respecting the attempt write barrier.
    void download_session(const TransferSessionParameters& parameters,
                         TransferEventEmitter& events,
                         TransferWriteBarrier& writes,
                         const std::function<bool()>& cancelled,
                         std::vector<PullSource> pool) const;

    // ---- P2SP-S3-3 dynamic middle-of-download source joining (design §3) ----

    /// Inject a source into a running sharded pull (design §3: a WS
    /// `falcon.swarm.onResourceAdded` notification → pool insertion → the
    /// next dispatch round consumes it). @p task_key is
    /// `std::to_string(task->id())`, the same key the bitmap store uses.
    ///
    /// The URL is deduped by normalize_url_key; the new source's EWMA is
    /// seeded at the current pool median (§3) and it is additionally marked
    /// for one fresh-source trial dispatch, so the join is actually consumed
    /// (median seeding alone ties it behind established sources and a
    /// saturated scheduler can starve it). In-flight shards are never
    /// migrated (§3).
    ///
    /// Returns false when no sharded pull is running for @p task_key, the
    /// pull's workers have already joined, or the URL is already in the
    /// pool. Thread-safe: may be called from any thread while download()
    /// runs.
    static bool add_source(const std::string& task_key, PullSource source);

    /// Source count of a running sharded pull (0 when none is running).
    /// Diagnostics / tests.
    static std::size_t running_source_count(const std::string& task_key);

    /// add_source for the pull pulling the resource identified by @p sha256_hex
    /// (a sharded pull is registered under its whole-file sha256 alongside its
    /// task key). @p sha256_hex must be lowercase 64-hex. Returns the number of
    /// running pulls that accepted the source (0 = none running for that
    /// resource, or the URL was already in the pool).
    static int add_source_for_resource(const std::string& sha256_hex,
                                        PullSource source);

private:
    struct PullExecution;

    void execute(PullExecution& execution,
                 std::vector<PullSource> pool) const;

    /// Probe a single source. Returns measured bytes/s over the performed
    /// window (0.0 on failure). out_206 reports whether the server honored
    /// the Range (false also for probe-level failures).
    double probe_source(const std::string& url, bool* out_206) const;

    // ---- internals shared with the anonymous-namespace engine code ----

    /// Per-source revival bookkeeping for §1.3/§2. degraded_hits bounds the
    /// per-task waste on a source that never serves a shard-shaped answer
    /// (each degraded session is instantly aborted, so the design's
    /// "degraded, not ejected" rule would otherwise retry it forever).
    struct SourceRuntime {
        std::chrono::steady_clock::time_point ejected_at{};
        bool revived_once = false;
        int degraded_hits = 0;
    };

    /// S3-3 live-pull registry: a running `download_sharded` publishes its
    /// scheduler mutex/condition variable and pool here for the lifetime of
    /// the worker threads, so `add_source` can inject a source under the
    /// same lock the scheduler uses. Pointers alias locals of the
    /// `download_sharded` frame; the frame stays alive until every worker has
    /// joined (the monitor is joined first, so `task` is not observed
    /// mid-teardown by the registry reader).
    struct ActivePull {
        std::string task_key;
        /// Whole-file sha256 of the resource this pull is fetching (§4).
        std::string sha256_hex;
        std::mutex* mutex;
        std::condition_variable* cv;
        std::vector<PullSource>* pool;
        std::vector<int>* in_flight;
        std::vector<SourceRuntime>* runtime;
        /// Flipped true when every worker has joined (add_source refuses
        /// after this — the frame is tearing down).
        std::atomic<bool>* finished;
    };
    /// RAII deregistration for an ActivePull entry (dtor unlinks the task
    /// key; a source added after the frame is gone is a refused no-op). The
    /// entry is only reachable while its pull is in flight: `unlist` runs
    /// under the pull's scheduler mutex with `finished` already set, so no
    /// reader holds the entry across the unlink, and a finished pull is never
    /// advertised to `add_source` / `add_source_for_resource`.
    struct ActivePullRegistration {
        std::string task_key;
        bool active = false;
        /// Unlink now (teardown path, caller holds the pull's scheduler
        /// mutex); the destructor calls it when still listed.
        void unlist();
        ~ActivePullRegistration();
    };
    static std::mutex registry_mutex_;
    static std::map<std::string, ActivePull> registry_;

    /// add_source with registry_mutex_ already held (add_source_for_resource
    /// walks the registry once for every matching pull).
    static bool add_source_locked(const std::string& task_key,
                                  PullSource source);

    /// One shard session result. Done = full shard written and verified
    /// against the requested length; Failed = transfer error / short body
    /// / HTTP >= 500 / non-range 4xx (source takes a failure, shard is
    /// reassigned); Degraded = non-206 Range answer (§2: source capped at
    /// one connection, not ejected, shard attempt budget NOT consumed);
    /// Aborted = pause/cancel observed (shard back to pending, nothing
    /// counted).
    enum class SessionOutcome { Done, Failed, Degraded, Aborted };

    /// Run one shard session on one source. out_fatal marks a local
    /// filesystem failure (temp file unopenable/unwritable — the caller
    /// fails the task immediately); out_http_code carries the final
    /// response status for ejection classification.
    SessionOutcome run_shard_session(PullExecution& execution,
                                     const PullSource& source,
                                     Bytes offset, Bytes length,
                                     const std::string& temp_path,
                                     SegmentStore::PersistCompleted persist_completed,
                                     SessionScratch& scratch,
                                     Bytes speed_limit_per_conn,
                                     bool* out_fatal,
                                     long* out_http_code) const;

    /// S3-1 transfer loop (unchanged semantics; extracted so download() can
    /// branch on the S3-2 sharded form by size/pool).
    void download_pick_one(PullExecution& execution, std::vector<PullSource> pool,
                           const std::string& sha256_hex) const;

    /// S3-2 sharded engine (design §1.3 scheduler + §2 reassignment + §4
    /// bitmap). total and sha256_hex are gate-guaranteed non-zero/valid.
    void download_sharded(PullExecution& execution, std::vector<PullSource> pool,
                          Bytes total, const std::string& sha256_hex) const;

    Config config_;
};

}  // namespace protocols
}  // namespace falcon
