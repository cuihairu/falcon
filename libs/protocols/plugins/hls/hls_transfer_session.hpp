#pragma once

#include <falcon/transfer_session.hpp>

#include <functional>
#include <string>
#include <vector>

namespace falcon::protocols {

struct HlsMediaSegment {
    std::string url;
    std::uint64_t sequence = 0;
};

/// One #EXT-X-STREAM-INF variant from an HLS master playlist.
struct HlsVariant {
    std::string url;
    std::uint64_t bandwidth = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string codecs;
    std::string name;
};

struct HlsPlaylist {
    std::vector<HlsMediaSegment> segments;
    std::vector<HlsVariant> variants;
    bool is_master = false;
    bool ended = false;
    std::uint64_t media_sequence = 0;
    std::uint32_t target_duration_seconds = 6;
};

[[nodiscard]] HlsPlaylist parse_hls_playlist(const std::string& body,
                                              const std::string& playlist_url);

/// Resolve a quality selector against a parsed master playlist.
/// "auto"/"best" = highest bandwidth, "worst" = lowest, "WxH" = exact
/// resolution, decimal = zero-based variant index. Throws on bad selectors.
[[nodiscard]] std::size_t select_hls_variant_index(
    const HlsPlaylist& playlist, const std::string& quality);

/// Return the request options for a playlist or segment URL. Credentials and
/// cookies from the original manifest request are dropped when the target
/// origin differs, so a live stream cannot redirect them to another host.
[[nodiscard]] DownloadOptions hls_options_for_url(
    const std::string& url, const std::string& source_origin,
    const DownloadOptions& options);

/// HLS owns playlist and media-segment scheduling. The fetcher streams chunks
/// to a sink and must stop when cancelled() becomes true.
class HlsTransferSession final : public TransferSession {
public:
    using ChunkSink = std::function<bool(const std::uint8_t*, std::size_t)>;
    using Cancelled = std::function<bool()>;
    using ResourceFetcher = std::function<void(const std::string&, const ChunkSink&,
                                               const Cancelled&)>;

    HlsTransferSession(TransferSessionParameters parameters, ResourceFetcher fetcher);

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
