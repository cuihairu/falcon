#pragma once

// Failure injection framework (test-only).
//
// Without FALCON_FAILURE_INJECTION (production builds) inject_failure is
// constexpr false, so `if (inject_failure(...) || real_call)` folds to
// `if (real_call)` with zero runtime overhead and zero code bloat.
//
// In test builds (automatically defined when FALCON_BUILD_TESTS=ON), set_injection /
// ScopedInjection makes the next check at the matching point return true, hitting
// existing defensive failure branches. The mask uses atomic operations and can be queried from any thread.

#include <atomic>
#include <cstddef>
#include <cstdint>
#if FALCON_FAILURE_INJECTION
#include <functional>
#include <mutex>
#endif

namespace falcon::detail {

// Injection point registry: append new points here; the mask holds at most 64.
enum class InjectPoint : uint32_t {
    // file_hash: calculate (in-memory one-shot hash) EVP defenses
    FileHashCalcCtxNew,
    FileHashCalcDigestInit,
    FileHashCalcDigestUpdate,
    FileHashCalcDigestFinal,
    // file_hash: calculate_streaming (chunked hash) EVP defenses
    FileHashStreamCtxNew,
    FileHashStreamDigestInit,
    FileHashStreamDigestUpdate,
    FileHashStreamDigestFinal,
    // libcurl handle creation (shared by storage browsers / WebCrawler;
    // tests are serialized by scoped injection, so no cross-test interference)
    CurlEasyInit,
    // config_manager: AES-256-GCM encryption EVP defenses
    ConfigEncryptCtxNew,
    ConfigEncryptInit,
    ConfigEncryptUpdate,
    ConfigEncryptFinal,
    // config_manager: AES-256-GCM decryption EVP defenses
    ConfigDecryptCtxNew,
    ConfigDecryptInit,
    ConfigDecryptSetTag,
    ConfigDecryptUpdate,
    // upyun: request signature (MD5 + HMAC-MD5) defense chain
    UpyunSigCtxNew,
    UpyunSigDigestInit,
    UpyunSigDigestUpdate,
    UpyunSigDigestFinal,
    UpyunSigHmacNull,
    // cos: request signature (SHA-256) defense chain
    CosShaCtxNew,
    CosShaDigestInit,
    CosShaDigestUpdate,
    CosShaDigestFinal,
    // DHT: UDP socket creation failure
    DhtSocketCreate,
    // JSON-RPC server: listening socket creation / listen failure
    RpcServerSocket,
    RpcServerListen,
    // WebSocket RPC client: send_all failure (shared by handshake and request frames)
    WsClientSendFail,
    // incremental_download: calculateHash EVP defenses
    IncrementalHashInit,
    IncrementalHashUpdate,
    IncrementalHashFinal,
    // daemon daemonization: fork / setsid failure (fork always succeeds on loopback; setsid
    // only fails for a session leader with a controlling terminal, so neither can be triggered naturally)
    DaemonizeForkFail,
    DaemonizeSetsidFail,
    DaemonizeFork2Fail,
    // falcon-swarmd server: listening socket creation / listen failure (binding port 0
    // always succeeds on loopback; mirrors RpcServerSocket/Listen)
    SwarmRdvSocket,
    SwarmRdvListen,
    // falcon-swarmd: Ed25519 sign/verify EVP defense chain (creation-point injections
    // short-circuit real creation to avoid leaks; EVP always succeeds with valid keys on loopback)
    SwarmSignCtxNew,
    SwarmSign,
    SwarmVerifyCtxNew,
    SwarmVerify,
    // OutputCommitter: simulate durable flush failure on the target volume (disk full / device error)
    OutputCommitFlush,
    // TransferWriteBarrier: delay write commits in tests to simulate a slow disk
    TransferWriteDelay,
    // password_manager：random_bytes and PBKDF2 derivation failure paths
    PasswordRandomSalt,
    PasswordDeriveKey,
};

enum class PublishTestPoint {
    BeforeBarrier,
    InsideBarrier,
    AfterCommitBeforeTerminalEvent,
    /// Seam between verification completion and publish start for multi-source/sharded downloads (DLC-103d/103e):
    /// the full-file digest is already known here, so cancellation-before-publish can be
    /// asserted deterministically without relying on slow chunked responses to interleave cancel.
    PrePublish,
};

#if FALCON_FAILURE_INJECTION
inline std::mutex& publish_test_mutex() {
    static std::mutex mutex;
    return mutex;
}
inline std::function<void(PublishTestPoint)>& publish_test_callback() {
    static std::function<void(PublishTestPoint)> callback;
    return callback;
}
inline void set_publish_test_callback(std::function<void(PublishTestPoint)> callback) {
    std::lock_guard<std::mutex> lock(publish_test_mutex());
    publish_test_callback() = std::move(callback);
}
inline void visit_publish_test_point(PublishTestPoint point) {
    std::function<void(PublishTestPoint)> callback;
    {
        std::lock_guard<std::mutex> lock(publish_test_mutex());
        callback = publish_test_callback();
    }
    if (callback) callback(point);
}
#else
inline constexpr void visit_publish_test_point(PublishTestPoint) {}
#endif

#if FALCON_FAILURE_INJECTION

// Injection mask capacity (matches the InjectPoint registry comment)
inline constexpr size_t kInjectPointCap = 64;

inline std::atomic<uint64_t>& injection_mask() {
    static std::atomic<uint64_t> mask{0};
    return mask;
}

// Hit-count observation table: incremented per injection hit, allowing tests to
// wait deterministically for N hits. Static storage zero-initializes the atomic
// counters (all-zero representation equals 0). Excluded entirely in production builds.
inline std::atomic<uint32_t>& injection_hit_slot(InjectPoint point) {
    static std::atomic<uint32_t> hits[kInjectPointCap];
    return hits[static_cast<size_t>(point)];
}

inline uint32_t injection_hit_count(InjectPoint point) {
    return injection_hit_slot(point).load(std::memory_order_relaxed);
}

inline bool inject_failure(InjectPoint point) {
    const bool hit = (injection_mask().load(std::memory_order_relaxed) &
                      (uint64_t{1} << static_cast<uint32_t>(point))) != 0;
    if (hit) {
        injection_hit_slot(point).fetch_add(1, std::memory_order_relaxed);
    }
    return hit;
}

inline void set_injection(InjectPoint point, bool enabled) {
    const uint64_t bit = uint64_t{1} << static_cast<uint32_t>(point);
    if (enabled) {
        injection_mask().fetch_or(bit, std::memory_order_relaxed);
    } else {
        injection_mask().fetch_and(~bit, std::memory_order_relaxed);
    }
}

// RAII: sets the injection on construction, clears it on destruction (exception-safe)
class ScopedInjection {
public:
    explicit ScopedInjection(InjectPoint point) : point_(point) {
        set_injection(point_, true);
    }
    ~ScopedInjection() { set_injection(point_, false); }
    ScopedInjection(const ScopedInjection&) = delete;
    ScopedInjection& operator=(const ScopedInjection&) = delete;

private:
    InjectPoint point_;
};

#else  // Production build: constant false, optimized away

inline constexpr bool inject_failure(InjectPoint) { return false; }
inline void set_injection(InjectPoint, bool) {}
// No-op accessors matching the test branch: injections never hit and counts stay 0 in production
inline constexpr uint32_t injection_hit_count(InjectPoint) { return 0; }

class ScopedInjection {
public:
    explicit ScopedInjection(InjectPoint) {}
};

#endif

}  // namespace falcon::detail
