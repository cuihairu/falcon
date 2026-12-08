#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace falcon {

/// Task ID type
using TaskId = std::uint64_t;

/// Invalid task ID constant
constexpr TaskId INVALID_TASK_ID = 0;

/// Command ID type
using CommandId = std::uint64_t;

/// Invalid command ID constant
constexpr CommandId INVALID_COMMAND_ID = 0;

/// Segment ID type (for segmented downloads)
using SegmentId = std::uint32_t;

/// Bytes type for file sizes
using Bytes = std::uint64_t;

/// Speed type (bytes per second)
using Speed = std::uint64_t;

/// Bytes per second type (alias for Speed)
using BytesPerSecond = Speed;

/// Time point type
using TimePoint = std::chrono::steady_clock::time_point;

/// Duration type
using Duration = std::chrono::steady_clock::duration;

/// File information structure
struct FileInfo {
    std::string url;
    std::string filename;
    std::string content_type;
    Bytes total_size = 0;
    bool supports_resume = false;
    TimePoint last_modified{};
    /// ETag（HTTP-date 之外的强验证器，续传 If-Range 首选）
    std::string etag;
    /// Last-Modified 原始头值（IMF-fixdate，续传 If-Range 的 etag 缺席回落）
    std::string last_modified_header;
    /// Whole-file sha256 known before the download starts (lowercase 64-hex;
    /// empty = unknown). Filling tracks: metalink document / sidecar probe
    /// (p2sp-network.md §6.4) — completion-derived is never "known during
    /// download". P2SP S3-1 multi-source gate precondition: provider query
    /// injection only engages when this field is non-empty (design
    /// p2sp-segmented-pull.md §1.1), so the §6.3 terminal whole-file sha256
    /// verification never lacks its hash. Single-source paths never consume
    /// this field — behavior unchanged.
    std::string expected_sha256;
};

/// Progress information
struct ProgressInfo {
    TaskId task_id = INVALID_TASK_ID;
    Bytes downloaded_bytes = 0;
    Bytes total_bytes = 0;
    Speed speed = 0;
    float progress = 0.0f;  // 0.0 ~ 1.0
    Duration elapsed{};
    Duration estimated_remaining{};
};

/// Task priority levels
enum class TaskPriority : int {
    Low = 0,
    Normal = 1,
    High = 2,
    Critical = 3
};

/// Convert TaskPriority to string
inline const char* to_string(TaskPriority priority) {
    switch (priority) {
        case TaskPriority::Low: return "Low";
        case TaskPriority::Normal: return "Normal";
        case TaskPriority::High: return "High";
        case TaskPriority::Critical: return "Critical";
        default: return "Unknown";
    }
}

}  // namespace falcon
