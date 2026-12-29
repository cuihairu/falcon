/**
 * @file playback_scheduler.hpp
 * @brief MED-006 Media 播放策略层：截止时间调度与首帧/卡顿记录
 *
 * 在后台下载并发占带宽时按播放截止时间分配取块优先级，并以注入时钟记录
 * 首帧时间与卡顿次数/时长；不持有 Stream、Cache 或 Swarm 实现。
 */
#pragma once

#include <cstdint>
#include <mutex>

#include <falcon/media/playback_policy.hpp>

namespace falcon::media {

enum class ScheduleAction {
    None,
    FetchCurrentHole,
    FetchLookahead,
    Prefetch,
    DeferToBackground,
};

struct PlaybackTick {
    DeadlineMs now_ms = 0;
    std::uint64_t cursor_offset = 0;
    /// 本 tick 待裁决的请求偏移；未设置时与 cursor_offset 相同。
    std::uint64_t request_offset = 0;
    bool has_request_offset = false;
    std::uint64_t available_ahead_bytes = 0;
    /// 同一时刻后台下载占用的估算字节预算（越大越需要保护播放缺块）。
    std::uint64_t background_bytes_per_tick = 0;
    DeadlineMs frame_deadline_ms = 100;
};

struct ScheduleDecision {
    ScheduleAction action = ScheduleAction::None;
    ChunkIndex chunk_index = 0;
    bool deadline_at_risk = false;
    DeadlineMs budget_ms = 0;
};

struct PlaybackTelemetry {
    bool first_frame_recorded = false;
    DeadlineMs first_frame_ms = 0;
    std::uint64_t frame_count = 0;
    std::uint64_t stall_count = 0;
    DeadlineMs total_stall_ms = 0;
    DeadlineMs max_stall_ms = 0;
};

class PlaybackDeadlineScheduler {
public:
    explicit PlaybackDeadlineScheduler(PlaybackBudget budget,
                                       DeadlineMs session_start_ms = 0);

    ScheduleDecision decide(const ContentManifest& manifest,
                            const PlaybackTick& tick) const;

    /// 帧按时交付：首帧记录相对 session_start_ms 的耗时，结束当前卡顿区间。
    void record_frame_arrival(DeadlineMs now_ms, bool stalled);
    /// 播放缓冲耗尽：开启卡顿区间；重复调用不会重复计数。
    void record_stall_start(DeadlineMs now_ms);

    PlaybackTelemetry telemetry() const;

private:
    mutable std::mutex mu_;
    PlaybackBudget budget_;
    DeadlineMs session_start_ms_;
    PlaybackTelemetry telemetry_;
    bool in_stall_ = false;
    DeadlineMs stall_start_ms_ = 0;
};

} // namespace falcon::media
