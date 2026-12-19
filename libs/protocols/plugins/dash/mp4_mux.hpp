#pragma once

#include <cstdint>
#include <vector>

namespace falcon::protocols {

/// Merge fragmented-MP4 DASH tracks into one playable fMP4 file.
///
/// The merger copies ISO-BMFF boxes verbatim except for track IDs in trak/trex/
/// tfhd, and interleaves media segments by tfdt so audio and video timelines
/// stay aligned. It intentionally rejects layouts whose sample offsets are not
/// relative to moof; rewriting absolute trun offsets is out of scope.
[[nodiscard]] std::vector<std::uint8_t> mux_dash_fmp4(
    const std::vector<std::uint8_t>& video_init,
    const std::vector<std::vector<std::uint8_t>>& video_segments,
    const std::vector<std::uint8_t>& audio_init,
    const std::vector<std::vector<std::uint8_t>>& audio_segments);

}  // namespace falcon::protocols
