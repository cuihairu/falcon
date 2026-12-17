#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace falcon {

/// Verification state published by a protocol session when it has a trusted
/// digest to check against. Kept independent of DownloadTask so execution
/// contracts can carry it without exposing mutable task state.
enum class VerificationStatus { InProgress, Passed, Failed };

struct VerificationInfo {
    std::string algorithm;
    std::string expected_hash;
    std::string calculated_hash;
    VerificationStatus status = VerificationStatus::InProgress;
};

/// Protocol-neutral seeding snapshot surfaced in a task snapshot.
struct SeedInfo {
    std::uint64_t uploaded_bytes = 0;
    std::uint64_t downloaded_bytes = 0;
    std::uint64_t total_size = 0;
    double seeded_seconds = 0.0;
    bool seeding_active = false;
    std::uint64_t upload_speed = 0;
    bool upload_active = false;
    std::string stop_reason;
};

/// Optional peer counters. An unset value means that the protocol cannot
/// report that counter; zero is a measured value.
struct PeerCounts {
    std::optional<std::uint64_t> seeders;
    std::optional<std::uint64_t> connections;
    std::optional<std::uint64_t> dht;
    std::optional<std::uint64_t> tracker;
    std::optional<std::uint64_t> pex;
};

}  // namespace falcon
