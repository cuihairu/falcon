#pragma once

#include <falcon/positioned_output.hpp>

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

namespace falcon {

struct SegmentRangeRecord {
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
    std::string source;
};

/// Per-engine shard bitmap persistence callbacks (injected via EngineConfig).
/// Keys are opaque checkpoint keys chosen by the puller (task + sha256 scope).
struct SegmentBitmapStore {
    std::function<std::vector<SegmentRangeRecord>(const std::string&)> load_completed;
    std::function<bool(const std::string&, const SegmentRangeRecord&)> upsert_completed;
    std::function<bool(const std::string&)> clear;
};

enum class SegmentCommitPoint {
    BeforeDataWrite,
    AfterDataPersisted,
    AfterRangeRegistered
};

/// Orders random-access data writes, durable file flush, then range metadata
/// registration. A registered range can therefore never get ahead of bytes.
class SegmentStore final {
public:
    using PersistCompleted = std::function<bool(const SegmentRangeRecord&)>;
    using FaultInjector = std::function<void(SegmentCommitPoint)>;

    explicit SegmentStore(const std::filesystem::path& path,
                          PersistCompleted persist = {},
                          FaultInjector fault_injector = {});

    void write_at(std::uint64_t offset, const void* data, std::size_t size);
    /// Flushes the temp file durably before registering this completed range.
    /// Returns false only when the metadata backend declines the registration.
    bool commit_range(std::uint64_t offset, std::uint64_t length,
                      std::string source = {});
    [[nodiscard]] std::vector<SegmentRangeRecord> committed_ranges() const;

private:
    PositionedOutput output_;
    PersistCompleted persist_;
    FaultInjector fault_injector_;
    mutable std::mutex mutex_;
    std::vector<SegmentRangeRecord> committed_ranges_;
};

} // namespace falcon
