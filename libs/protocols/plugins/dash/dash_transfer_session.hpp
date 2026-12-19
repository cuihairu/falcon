#pragma once

#include <falcon/transfer_session.hpp>

#include <functional>
#include <string>

namespace falcon::protocols {

/// DASH point-and-play (VoD) transfer session. It downloads selected video and
/// audio Representations and publishes a single fragmented MP4 with both
/// tracks interleaved on their media timelines.
class DashTransferSession final : public TransferSession {
public:
    using ChunkSink = std::function<bool(const std::uint8_t*, std::size_t)>;
    using Cancelled = std::function<bool()>;
    using ResourceFetcher = std::function<void(const std::string&, const ChunkSink&,
                                               const Cancelled&)>;

    DashTransferSession(TransferSessionParameters parameters, ResourceFetcher fetcher);

    [[nodiscard]] const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }
    [[nodiscard]] Capabilities capabilities() const noexcept override {
        return {static_cast<bool>(parameters_.flow_budget), false,
                static_cast<bool>(parameters_.write_buffer_budget)};
    }
    void run(TransferEventEmitter& events, TransferWriteBarrier& writes,
             const std::function<bool()>& cancelled) override;

private:
    TransferSessionParameters parameters_;
    ResourceFetcher fetcher_;
};

}  // namespace falcon::protocols
