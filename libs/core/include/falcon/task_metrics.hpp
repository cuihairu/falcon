#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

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

/// One observed connection endpoint for the task detail connection views.
/// Protocol-neutral so both libtorrent peers and HTTP mirrors can populate it.
struct ConnectionRow {
    std::string endpoint;   // "ip:port", tracker URL, or mirror URL
    std::string client;     // Peer client string or protocol label
    std::string source;     // "tracker", "dht", "pex", "lsd", "incoming", "mirror"
    std::string status;     // "downloading", "uploading", "seed", "connecting", "active"
    std::uint64_t down_speed = 0;
    std::uint64_t up_speed = 0;
    std::uint64_t downloaded = 0;
    std::uint64_t uploaded = 0;
    double progress = 0.0;  // 0..1
};

/// Optional peer counters. An unset value means that the protocol cannot
/// report that counter; zero is a measured value.
struct PeerCounts {
    std::optional<std::uint64_t> seeders;
    std::optional<std::uint64_t> connections;
    std::optional<std::uint64_t> dht;
    std::optional<std::uint64_t> tracker;
    std::optional<std::uint64_t> pex;
    std::vector<ConnectionRow> connection_rows;
};

}  // namespace falcon
