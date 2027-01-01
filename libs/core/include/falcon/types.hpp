#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <string>

namespace falcon {

/// Task ID type
using TaskId = std::uint64_t;
using TaskGeneration = std::uint64_t;

/// Stable identity of the node that owns a task. Empty only on objects created
/// outside an engine; engines assign an instance ID unless configured explicitly.
using NodeId = std::string;

/// A task's globally distinguishable identity. TaskId remains compact and
/// node-local for persistence and existing protocol callbacks.
struct TaskKey {
    NodeId node_id;
    TaskId task_id = 0;

    friend bool operator==(const TaskKey& a, const TaskKey& b) noexcept {
        return a.node_id == b.node_id && a.task_id == b.task_id;
    }
    friend bool operator!=(const TaskKey& a, const TaskKey& b) noexcept { return !(a == b); }
};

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
    /// Opaque scope of a checkpoint validated by the transfer provider.
    /// Empty for ordinary sessions. Never carries a signed URL.
    std::string resume_scope;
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

enum class TaskCommandKind : std::uint8_t { Start, Pause, Resume, Cancel, SetPriority };

/// Value command contract. CommandId allows a later application service to
/// deduplicate retries without binding the core to a transport or RPC format.
struct TaskCommand {
    CommandId command_id = INVALID_COMMAND_ID;
    TaskKey task;
    TaskCommandKind kind = TaskCommandKind::Start;
    TaskPriority priority = TaskPriority::Normal;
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
