#pragma once

#include <falcon/protocol_handler.hpp>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <stdexcept>

namespace falcon::protocols {

/// Callbacks emitted by a protocol-native torrent session. Piece scheduling
/// remains inside the native engine; the core receives aggregate progress.
struct BitTorrentSessionCallbacks {
    std::function<void(Bytes, Bytes, BytesPerSecond)> piece_progress;
    /// Wire payload received since the previous native status snapshot.
    /// Retransmitted payload is charged even though progress stays absolute.
    std::function<void(Bytes)> wire_bytes;
    std::function<void(const SeedInfo&, const PeerCounts&)> telemetry;
    std::function<bool()> stop_seeding_requested;
};

/// One native torrent execution. Implementations own peer discovery, piece
/// selection, verification and disk state; they never split work in the core.
class BitTorrentNativeSession {
public:
    virtual ~BitTorrentNativeSession() = default;
    /// Synchronous boundary: return only after peer/piece callbacks have
    /// drained, and throw on terminal native-engine errors.
    virtual void run(const TransferSessionParameters& parameters,
                     const BitTorrentSessionCallbacks& callbacks,
                     const std::function<bool()>& cancelled) = 0;
};

/// TransferSession adapter that maps native peer/piece callbacks to the
/// shared event path. A single adapter owns exactly one native session object.
class BitTorrentTransferSession final : public TransferSession {
public:
    using Factory = std::function<std::unique_ptr<BitTorrentNativeSession>(
        const TransferSessionParameters&)>;

    BitTorrentTransferSession(TransferSessionParameters parameters,
                              const Factory& factory,
                              std::function<bool()> stop_seeding_requested = {})
        : parameters_(std::move(parameters)),
          native_(factory ? factory(parameters_) : nullptr),
          stop_seeding_requested_(std::move(stop_seeding_requested)) {
        if (!native_) throw std::invalid_argument("Native torrent session is null");
    }

    [[nodiscard]] const TransferSessionParameters& parameters() const noexcept override {
        return parameters_;
    }

    [[nodiscard]] Capabilities capabilities() const noexcept override {
        // libtorrent owns peer scheduling as one task session. Peer-level
        // flow leases and shared write-buffer backpressure are unavailable;
        // the adapter applies the current rate limit to the torrent handle.
        return {false, true, false};
    }

    void run(TransferEventEmitter& events, TransferWriteBarrier&,
             const std::function<bool()>& cancelled) override {
        BitTorrentSessionCallbacks callbacks;
        callbacks.piece_progress = [&events](Bytes downloaded, Bytes total,
                                             BytesPerSecond speed) {
            events.emit(TransferEventKind::Progress, downloaded, total, speed);
        };
        callbacks.wire_bytes = [this, &cancelled](Bytes bytes) {
            if (bytes == 0 || !parameters_.bandwidth_budget) return;
            const auto burst = parameters_.bandwidth_budget->burst();
            auto remaining = bytes;
            while (remaining > 0) {
                const auto charge = burst > 0 ? std::min(remaining, burst) : remaining;
                if (!parameters_.bandwidth_budget->consume(
                        charge, std::chrono::seconds(30), cancelled) && !cancelled()) {
                    throw std::runtime_error(
                        "Timed out waiting for BitTorrent bandwidth budget");
                }
                remaining -= charge;
            }
        };
        callbacks.telemetry = [&events](const SeedInfo& seed,
                                        const PeerCounts& peers) {
            events.emit(TransferEventKind::Telemetry, seed.downloaded_bytes,
                        seed.total_size, seed.upload_speed, {}, std::nullopt,
                        seed, peers);
        };
        callbacks.stop_seeding_requested = stop_seeding_requested_;
        native_->run(parameters_, callbacks, cancelled);
        if (!cancelled()) {
            events.emit(TransferEventKind::Completed);
        }
    }

private:
    const TransferSessionParameters parameters_;
    std::unique_ptr<BitTorrentNativeSession> native_;
    std::function<bool()> stop_seeding_requested_;
};

}  // namespace falcon::protocols
