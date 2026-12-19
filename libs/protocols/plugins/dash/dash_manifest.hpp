#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace falcon::protocols {

struct DashRepresentation {
    std::string id;
    std::string bandwidth_text;
    std::uint64_t bandwidth = 0;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::string codecs;
    std::string mime_type;
    std::string initialization_url;
    std::string media_url_template;
    std::uint64_t start_number = 1;
    std::uint64_t timescale = 1;
    double segment_duration_seconds = 0;
};

struct DashAdaptationSet {
    std::string content_type;
    std::string mime_type;
    std::string codecs;
    std::vector<DashRepresentation> representations;
};

struct DashManifest {
    double duration_seconds = 0;
    std::vector<DashAdaptationSet> adaptation_sets;
};

[[nodiscard]] DashManifest parse_dash_manifest(const std::string& body,
                                                const std::string& manifest_url);

enum class DashTrackKind { Video, Audio };

struct DashTrackSelection {
    std::size_t adaptation_set = 0;
    std::size_t representation = 0;
    std::string url;
};

struct DashTrackPlan {
    DashTrackSelection video;
    DashTrackSelection audio;
    /// Non-empty when the selected Representation carries muxed A/V and
    /// no separate audio track is needed.
    std::string note;
};

/// Select one video and one audio Representation. "auto"/"best" prefer the
/// highest bandwidth, "worst" the lowest, and any other value matches an
/// explicit Representation id. Throws when a required track is unavailable.
[[nodiscard]] DashTrackPlan select_dash_tracks(
    const DashManifest& manifest,
    const std::string& manifest_url,
    const std::string& video_selector,
    const std::string& audio_selector);

/// Expand $Number$ / $RepresentationID$ / $Bandwidth$ in SegmentTemplate@media.
[[nodiscard]] std::string dash_segment_url(const DashRepresentation& rep,
                                            std::uint64_t number);

}  // namespace falcon::protocols
