#include <falcon/media/random_access_reader.hpp>

#include <algorithm>
#include <chrono>

namespace falcon::media {

DeadlineMs default_steady_clock_ms() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    return static_cast<DeadlineMs>(
        std::chrono::duration_cast<std::chrono::milliseconds>(now).count());
}

RandomAccessReader::RandomAccessReader(std::shared_ptr<IByteSource> upstream,
                                       ByteCount total_size,
                                       std::uint64_t expected_version,
                                       SteadyClockMs clock,
                                       std::size_t max_short_read_attempts)
    : upstream_(std::move(upstream))
    , total_size_(total_size)
    , version_(expected_version)
    , clock_(std::move(clock) ? std::move(clock) : default_steady_clock_ms)
    , max_attempts_(std::max<std::size_t>(1, max_short_read_attempts)) {}

RandomAccessReader::Gate RandomAccessReader::check_gate(
    const ByteReadRequest& request, DeadlineMs now, DeadlineMs absolute_deadline) const {
    if (closed_.load() || (request.generation > 0 &&
        request.generation <= cancelled_generation_.load())) {
        return Gate::Cancelled;
    }
    if (request.expected_version != version_) return Gate::VersionChanged;
    if (now >= absolute_deadline) return Gate::Timeout;
    if (request.offset >= total_size_) return Gate::Eof;
    return Gate::Proceed;
}

void RandomAccessReader::cancel_pending_reads(std::uint64_t generation) {
    {
        std::lock_guard<std::mutex> lock(gate_mutex_);
        if (generation > cancelled_generation_.load()) {
            cancelled_generation_.store(generation);
        }
    }
    gate_cv_.notify_all();
}

void RandomAccessReader::close() {
    closed_.store(true);
    gate_cv_.notify_all();
}

bool RandomAccessReader::supports_random_access() const {
    return upstream_ && upstream_->supports_random_access();
}

ByteReadResult RandomAccessReader::read_at(const ByteReadRequest& request,
                                           void* destination,
                                           std::size_t destination_capacity) {
    ByteReadResult result;
    if (!upstream_ || !is_valid_read_request(request, destination, destination_capacity)) {
        result.status = ByteReadStatus::Unavailable;
        return result;
    }

    const DeadlineMs start = clock_();
    const DeadlineMs deadline = start + request.deadline_ms;
    result.observed_version = version_;
    auto* bytes = static_cast<unsigned char*>(destination);

    const Gate initial_gate = check_gate(request, start, deadline);
    if (initial_gate == Gate::Cancelled) {
        result.status = ByteReadStatus::Cancelled;
        return result;
    }
    if (initial_gate == Gate::VersionChanged) {
        result.status = ByteReadStatus::VersionChanged;
        result.observed_version = version_ + 1;
        return result;
    }
    if (initial_gate == Gate::Timeout) {
        result.status = ByteReadStatus::Timeout;
        return result;
    }
    if (initial_gate == Gate::Eof) {
        result.status = ByteReadStatus::Eof;
        return result;
    }

    const ByteCount want = std::min(request.max_bytes, total_size_ - request.offset);
    ByteCount done = 0;

    for (std::size_t attempt = 0; done < want && attempt < max_attempts_; ++attempt) {
        const DeadlineMs now = clock_();
        const Gate gate = check_gate(request, now, deadline);
        if (gate != Gate::Proceed) {
            result.status = gate == Gate::Cancelled ? ByteReadStatus::Cancelled
                          : gate == Gate::VersionChanged ? ByteReadStatus::VersionChanged
                          : gate == Gate::Eof ? (done > 0 ? ByteReadStatus::ShortRead
                                                          : ByteReadStatus::Eof)
                                              : (done > 0 ? ByteReadStatus::ShortRead
                                                          : ByteReadStatus::Timeout);
            result.observed_version = gate == Gate::VersionChanged ? version_ + 1 : version_;
            break;
        }

        ByteReadRequest sub = request;
        sub.offset = request.offset + done;
        sub.max_bytes = want - done;
        sub.deadline_ms = deadline > now ? deadline - now : 0;

        const auto part = upstream_->read_at(sub, bytes + done,
                                             static_cast<std::size_t>(want - done));
        // Late bytes arriving after cancel/close/version change must never be
        // handed to the caller (prevents stale-generation playback data).
        const Gate after_gate = check_gate(request, clock_(), deadline);
        if (after_gate == Gate::Cancelled || after_gate == Gate::VersionChanged) {
            result.status = after_gate == Gate::Cancelled ? ByteReadStatus::Cancelled
                                                          : ByteReadStatus::VersionChanged;
            result.observed_version = after_gate == Gate::VersionChanged
                                          ? (part.observed_version ? part.observed_version
                                                                   : version_ + 1)
                                          : version_;
            break;
        }
        if (part.status == ByteReadStatus::VersionChanged || part.observed_version != 0) {
            result.observed_version = part.observed_version;
        }
        const ByteCount advanced = std::min(part.bytes_read, sub.max_bytes);

        switch (part.status) {
            case ByteReadStatus::Ok:
                if (advanced == 0) {
                    result.status = done > 0 ? ByteReadStatus::ShortRead
                                             : ByteReadStatus::Unavailable;
                } else {
                    done += advanced;
                    result.status = ByteReadStatus::Ok;
                }
                break;
            case ByteReadStatus::ShortRead:
                done += advanced;
                result.status = ByteReadStatus::ShortRead;
                // A short read with forward progress is coalesced until want
                // bytes are collected or the deadline/gate interrupts.
                if (advanced == 0) {
                    result.status = ByteReadStatus::Unavailable;
                }
                break;
            case ByteReadStatus::Eof:
                result.status = done > 0 ? ByteReadStatus::ShortRead : ByteReadStatus::Eof;
                break;
            case ByteReadStatus::Timeout:
                done += advanced;
                result.status = done > 0 ? ByteReadStatus::ShortRead : ByteReadStatus::Timeout;
                break;
            case ByteReadStatus::Cancelled:
                done += advanced;
                result.status = ByteReadStatus::Cancelled;
                break;
            case ByteReadStatus::VersionChanged:
                done += advanced;
                result.status = ByteReadStatus::VersionChanged;
                break;
            case ByteReadStatus::Unavailable:
                done += advanced;
                result.status = ByteReadStatus::Unavailable;
                break;
        }
        if (result.status != ByteReadStatus::Ok &&
            result.status != ByteReadStatus::ShortRead) {
            break;
        }
    }

    result.bytes_read = done;
    if (done == want && (result.status == ByteReadStatus::Ok ||
                         result.status == ByteReadStatus::ShortRead)) {
        result.status = ByteReadStatus::Ok;
    }
    return result;
}

} // namespace falcon::media
