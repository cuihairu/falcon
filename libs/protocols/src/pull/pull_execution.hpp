#pragma once

#include <falcon/resume_interval_contract.hpp>
#include <falcon/pull/segmented_puller.hpp>

#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/exceptions.hpp>
#include <falcon/logger.hpp>
#include <falcon/output_committer.hpp>
#include <falcon/protocols/file_hash.hpp>
#include <algorithm>
#include <cctype>
#include <chrono>

namespace falcon::protocols {
namespace pull_detail {
inline std::string to_lower_copy(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline std::string budget_host_key(const std::string& url) {
    const auto scheme = url.find("://");
    if (scheme == std::string::npos) return "unknown";
    const auto begin = scheme + 3;
    const auto end = url.find_first_of("/?#", begin);
    auto authority = url.substr(begin, end == std::string::npos
                                         ? std::string::npos : end - begin);
    const auto at = authority.rfind('@');
    if (at != std::string::npos) authority.erase(0, at + 1);
    return to_lower_copy(std::move(authority));
}

} // namespace pull_detail

struct SegmentedPuller::PullExecution {
    DownloadTask::Ptr legacy_task;
    TransferSessionParameters parameters;
    TransferEventEmitter* events = nullptr;
    TransferWriteBarrier* writes = nullptr;
    std::function<bool()> cancelled;
    std::function<bool()> paused;

    const DownloadOptions& options() const {
        return legacy_task ? legacy_task->options() : parameters.options;
    }
    const FileInfo& file_info() const {
        return legacy_task ? legacy_task->file_info() : parameters.file_info;
    }
    const std::string& output_path() const {
        return legacy_task ? legacy_task->output_path() : parameters.output_path;
    }
    std::string task_key() const {
        return std::to_string(legacy_task ? legacy_task->id()
                                          : parameters.task.task_id);
    }
    TaskStatus status() const {
        if (legacy_task) return legacy_task->status();
        if (cancelled && cancelled()) {
            return paused && paused() ? TaskStatus::Paused : TaskStatus::Cancelled;
        }
        return TaskStatus::Downloading;
    }
    bool has_flow_budget() const {
        return !legacy_task && static_cast<bool>(parameters.flow_budget);
    }
    std::optional<DataFlowBudget::Lease> acquire_flow(
        const std::string& url) const {
        if (!has_flow_budget()) return std::nullopt;
        return parameters.flow_budget->acquire(
            parameters.task.node_id + ":" +
                std::to_string(parameters.task.task_id),
            pull_detail::budget_host_key(url), std::chrono::hours(24), cancelled,
            parameters.flow_weight);
    }
    bool commit_payload(std::size_t bytes,
                        const std::function<void()>& commit) const {
        std::optional<PendingWriteBudget::Reservation> reservation;
        if (!legacy_task && parameters.write_buffer_budget) {
            reservation = parameters.write_buffer_budget->reserve(
                bytes, std::chrono::hours(24), cancelled);
            if (!reservation) return false;
        }
        if (!legacy_task && parameters.bandwidth_budget &&
            !parameters.bandwidth_budget->consume(
                bytes, std::chrono::hours(24), cancelled)) {
            return false;
        }
        if (writes) return writes->write(commit);
        commit();
        return true;
    }
    BytesPerSecond session_rate_limit() const {
        if (legacy_task) return options().speed_limit;
        auto rate = current_rate_limit(parameters);
        if (options().speed_limit > 0 &&
            (rate == 0 || options().speed_limit < rate)) {
            rate = options().speed_limit;
        }
        return rate;
    }
    void update_progress(Bytes downloaded, Bytes total, BytesPerSecond speed) {
        if (legacy_task) {
            legacy_task->update_progress(downloaded, total, speed);
        } else if (events) {
            events->emit(TransferEventKind::Progress, downloaded, total, speed);
        }
    }
    FileIntegrityResult verify(const std::string& path,
                               std::optional<std::uint64_t> expected_size,
                               const std::string& digest) {
        if (!legacy_task && events && !digest.empty()) {
            VerificationInfo info;
            info.algorithm = "sha-256";
            info.expected_hash = digest;
            info.status = VerificationStatus::InProgress;
            events->emit(TransferEventKind::Verification,
                         expected_size.value_or(0), expected_size.value_or(0), 0,
                         {}, std::nullopt, std::nullopt, std::nullopt, info);
        }
        auto result = verify_download_integrity(
            legacy_task, path, expected_size, digest, HashAlgorithm::SHA256);
        if (!legacy_task && events) {
            if (digest.empty()) {
                events->emit(TransferEventKind::Verification);
            } else {
                VerificationInfo info;
                info.algorithm = "sha-256";
                info.expected_hash = digest;
                info.calculated_hash = result.calculated_digest;
                info.status = result.verified ? VerificationStatus::Passed
                                               : VerificationStatus::Failed;
                events->emit(TransferEventKind::Verification,
                             result.actual_size, result.actual_size, 0,
                             {}, std::nullopt, std::nullopt, std::nullopt, info);
            }
        }
        return result;
    }
    void complete(Bytes size) {
        if (legacy_task) {
            if (size > 0) {
                const auto total = file_info().total_size > 0
                    ? file_info().total_size : size;
                legacy_task->update_progress(size, total, 0);
            }
            legacy_task->set_status(TaskStatus::Completed);
            return;
        }
        if (!events) return;
        events->emit(TransferEventKind::OutputReady, size, size, 0, output_path());
        events->emit(TransferEventKind::Progress, size, size, 0);
        if (events->emit(TransferEventKind::Completed, size, size))
            (void)OutputCommitter::complete(output_path());
    }
};

} // namespace falcon::protocols
