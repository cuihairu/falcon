/**
 * @file random_access_reader.hpp
 * @brief MED-002 Stream 读取层：面向播放器的随机读取与生命周期语义
 *
 * 将底层 IByteSource 的分段返回归一为一次 read_at 结果，明确区分短读、
 * 取消、超时、EOF、源版本变更与并发关闭；不引入缓存或播放策略依赖。
 */
#pragma once

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>

#include <falcon/media/byte_source.hpp>

namespace falcon::media {

using SteadyClockMs = std::function<DeadlineMs()>;

/// 默认时钟返回单调毫秒计数（std::chrono::steady_clock）。
DeadlineMs default_steady_clock_ms();

/// 随机读取器：对上游按顺序补读短读，遵守截止时间、代次取消、版本校验和关闭。
class RandomAccessReader final : public IByteSource {
public:
    RandomAccessReader(std::shared_ptr<IByteSource> upstream,
                       ByteCount total_size,
                       std::uint64_t expected_version = 0,
                       SteadyClockMs clock = default_steady_clock_ms,
                       std::size_t max_short_read_attempts = 256);

    ByteReadResult read_at(const ByteReadRequest& request,
                           void* destination,
                           std::size_t destination_capacity) override;
    void cancel_pending_reads(std::uint64_t generation) override;
    bool supports_random_access() const override;

    /// 并发关闭：所有后续与在途读取返回 Cancelled，不等待上游自然超时。
    void close();
    bool is_closed() const { return closed_.load(); }
    std::uint64_t cancelled_generation() const { return cancelled_generation_.load(); }

private:
    enum class Gate { Proceed, Cancelled, Timeout, VersionChanged, Eof };
    Gate check_gate(const ByteReadRequest& request,
                    DeadlineMs now,
                    DeadlineMs absolute_deadline) const;

    std::shared_ptr<IByteSource> upstream_;
    ByteCount total_size_;
    std::uint64_t version_;
    SteadyClockMs clock_;
    std::size_t max_attempts_;

    mutable std::mutex gate_mutex_;
    std::condition_variable gate_cv_;
    std::atomic<bool> closed_{false};
    std::atomic<std::uint64_t> cancelled_generation_{0};
};

} // namespace falcon::media
