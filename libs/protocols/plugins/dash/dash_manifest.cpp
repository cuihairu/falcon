#include "dash_manifest.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <regex>
#include <stdexcept>

namespace falcon::protocols {
namespace {

std::string trim(std::string value) {
    const auto first = value.find_first_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const auto last = value.find_last_not_of(" \t\r\n");
    return value.substr(first, last - first + 1);
}

std::map<std::string, std::string> parse_attributes(const std::string& text) {
    std::map<std::string, std::string> result;
    std::regex attribute(R"RX(([A-Za-z_:][-A-Za-z0-9_:.]*)\s*=\s*"([^"]*)")RX");
    auto begin = std::sregex_iterator(text.begin(), text.end(), attribute);
    const auto end = std::sregex_iterator();
    for (; begin != end; ++begin) {
        result[(*begin)[1].str()] = (*begin)[2].str();
    }
    return result;
}

std::string attribute(const std::map<std::string, std::string>& attrs,
                      const std::string& key) {
    const auto it = attrs.find(key);
    return it == attrs.end() ? std::string{} : it->second;
}

std::uint64_t parse_uint(const std::string& value, std::uint64_t fallback = 0) {
    try {
        return std::stoull(value);
    } catch (...) {
        return fallback;
    }
}

double parse_seconds(const std::string& value) {
    if (value.empty()) return 0;
    std::regex pattern(R"(PT(?:(\d+)H)?(?:(\d+)M)?(?:(\d+(?:\.\d+)?)S)?)");
    std::smatch match;
    if (!std::regex_match(value, match, pattern)) return 0;
    double seconds = 0;
    if (match[1].matched) seconds += parse_uint(match[1].str()) * 3600.0;
    if (match[2].matched) seconds += parse_uint(match[2].str()) * 60.0;
    if (match[3].matched) {
        try {
            seconds += std::stod(match[3].str());
        } catch (...) {
        }
    }
    return seconds;
}

std::string resolve_url(const std::string& reference, const std::string& base) {
    if (reference.empty()) return {};
    if (reference.find("://") != std::string::npos) return reference;
    const auto scheme = base.find("://");
    if (scheme == std::string::npos) return reference;
    if (reference.rfind("//", 0) == 0) return base.substr(0, scheme) + ":" + reference;
    const auto authority_end = base.find('/', scheme + 3);
    const auto origin = authority_end == std::string::npos
                            ? base
                            : base.substr(0, authority_end);
    if (reference.front() == '/') return origin + reference;
    const auto query = base.find_first_of("?#");
    const auto clean = base.substr(0, query);
    const auto slash = clean.find_last_of('/');
    return (slash == std::string::npos ? clean + "/" : clean.substr(0, slash + 1)) +
           reference;
}

std::string expand_template(std::string pattern, const DashRepresentation& rep,
                            std::uint64_t number, double time) {
    auto replace_all = [&](const std::string& token, const std::string& value) {
        std::size_t pos = 0;
        while ((pos = pattern.find(token, pos)) != std::string::npos) {
            pattern.replace(pos, token.size(), value);
            pos += value.size();
        }
    };
    replace_all("$RepresentationID$", rep.id);
    replace_all("$Bandwidth$", rep.bandwidth_text);
    replace_all("$Number$", std::to_string(number));
    if (time > 0 && static_cast<std::uint64_t>(time) == time) {
        replace_all("$Time$", std::to_string(static_cast<std::uint64_t>(time)));
    }
    return pattern;
}

bool is_video_codec(const std::string& codecs) {
    const auto lower = [](std::string value) {
        std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return value;
    };
    const auto value = lower(codecs);
    return value.rfind("avc", 0) == 0 || value.rfind("hvc", 0) == 0 ||
           value.rfind("hev", 0) == 0 || value.rfind("vp0", 0) == 0 ||
           value.rfind("vp1", 0) == 0 || value.rfind("av1", 0) == 0;
}

bool is_audio_codec(const std::string& codecs) {
    auto value = codecs;
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value.rfind("mp4a", 0) == 0 || value.rfind("ac-3", 0) == 0 ||
           value.rfind("ec-3", 0) == 0 || value.rfind("opus", 0) == 0 ||
           value.rfind("flac", 0) == 0;
}

std::size_t choose_representation(const std::vector<DashRepresentation>& reps,
                                  const std::string& selector) {
    if (reps.empty()) throw std::runtime_error("DASH AdaptationSet has no Representation");
    if (selector != "auto" && selector != "best" && selector != "worst") {
        for (std::size_t i = 0; i < reps.size(); ++i) {
            if (reps[i].id == selector) return i;
        }
        throw std::runtime_error("DASH track not available: " + selector);
    }
    std::size_t chosen = 0;
    for (std::size_t i = 1; i < reps.size(); ++i) {
        const bool better = selector == "worst"
                                ? reps[i].bandwidth < reps[chosen].bandwidth
                                : reps[i].bandwidth > reps[chosen].bandwidth;
        if (better) chosen = i;
    }
    return chosen;
}

}  // namespace

DashManifest parse_dash_manifest(const std::string& body,
                                  const std::string& manifest_url) {
    DashManifest manifest;
    std::regex mpd_tag(R"(<MPD\b([^>]*)>)");
    std::smatch mpd_match;
    if (!std::regex_search(body, mpd_match, mpd_tag)) {
        throw std::runtime_error("Invalid DASH manifest: missing MPD element");
    }
    const auto mpd_attrs = parse_attributes(mpd_match[1].str());
    manifest.duration_seconds = parse_seconds(attribute(mpd_attrs, "duration"));

    std::regex set_tag(R"(<AdaptationSet\b([^>]*)>([\s\S]*?)</AdaptationSet>)");
    auto set_begin = std::sregex_iterator(body.begin(), body.end(), set_tag);
    const auto set_end = std::sregex_iterator();
    for (; set_begin != set_end; ++set_begin) {
        DashAdaptationSet set;
        const auto set_attrs = parse_attributes((*set_begin)[1].str());
        set.content_type = attribute(set_attrs, "contentType");
        set.mime_type = attribute(set_attrs, "mimeType");
        set.codecs = attribute(set_attrs, "codecs");
        const auto set_body = (*set_begin)[2].str();

        std::map<std::string, std::string> set_template;
        std::regex template_tag(R"(<SegmentTemplate\b([^>]*)>)");
        std::smatch template_match;
        if (std::regex_search(set_body, template_match, template_tag)) {
            set_template = parse_attributes(template_match[1].str());
        }
        std::string base_url;
        std::regex base_tag(R"(<BaseURL>([^<]+)</BaseURL>)");
        std::smatch base_match;
        if (std::regex_search(set_body, base_match, base_tag)) {
            base_url = trim(base_match[1].str());
        }

        std::regex rep_tag(R"(<Representation\b([^>]*?)(?:/>|>([\s\S]*?)</Representation>))");
        auto rep_begin = std::sregex_iterator(set_body.begin(), set_body.end(), rep_tag);
        const auto rep_end = std::sregex_iterator();
        for (; rep_begin != rep_end; ++rep_begin) {
            const auto attrs = parse_attributes((*rep_begin)[1].str());
            DashRepresentation rep;
            rep.id = attribute(attrs, "id");
            rep.bandwidth_text = attribute(attrs, "bandwidth");
            rep.bandwidth = parse_uint(rep.bandwidth_text);
            const auto resolution = attribute(attrs, "resolution");
            const auto x = resolution.find('x');
            if (x != std::string::npos) {
                rep.width = static_cast<std::uint32_t>(parse_uint(resolution.substr(0, x)));
                rep.height = static_cast<std::uint32_t>(parse_uint(resolution.substr(x + 1)));
            }
            rep.codecs = attribute(attrs, "codecs");
            if (rep.codecs.empty()) rep.codecs = set.codecs;
            rep.mime_type = attribute(attrs, "mimeType");
            if (rep.mime_type.empty()) rep.mime_type = set.mime_type;

            auto segment = set_template;
            const std::string rep_body = (*rep_begin)[2].str();
            std::smatch rep_template_match;
            if (std::regex_search(rep_body, rep_template_match, template_tag)) {
                auto rep_template = parse_attributes(rep_template_match[1].str());
                for (const auto& [key, value] : rep_template) segment[key] = value;
            }

            const auto init = attribute(segment, "initialization");
            const auto media = attribute(segment, "media");
            if (init.empty() || media.empty()) {
                throw std::runtime_error("DASH Representation is missing SegmentTemplate");
            }
            rep.initialization_url = resolve_url(expand_template(init, rep, 0, 0),
                                                 base_url.empty() ? manifest_url
                                                                  : resolve_url(base_url, manifest_url));
            rep.media_url_template = resolve_url(
                media, base_url.empty() ? manifest_url
                                        : resolve_url(base_url, manifest_url));
            rep.start_number = parse_uint(attribute(segment, "startNumber"), 1);
            rep.timescale = parse_uint(attribute(segment, "timescale"), 1);
            rep.segment_duration_seconds =
                static_cast<double>(parse_uint(attribute(segment, "duration"))) /
                static_cast<double>(rep.timescale == 0 ? 1 : rep.timescale);
            set.representations.push_back(std::move(rep));
        }
        if (!set.representations.empty()) manifest.adaptation_sets.push_back(std::move(set));
    }
    return manifest;
}

DashTrackPlan select_dash_tracks(const DashManifest& manifest,
                                  const std::string& manifest_url,
                                  const std::string& video_selector,
                                  const std::string& audio_selector) {
    DashTrackPlan plan;
    bool have_video = false;
    std::size_t video_set = 0;
    for (std::size_t i = 0; i < manifest.adaptation_sets.size(); ++i) {
        const auto& set = manifest.adaptation_sets[i];
        const bool video = set.content_type == "video" ||
                           set.mime_type.rfind("video/", 0) == 0 ||
                           is_video_codec(set.codecs);
        if (video && !have_video) {
            have_video = true;
            video_set = i;
            break;
        }
    }
    if (!have_video) throw std::runtime_error("DASH manifest has no video AdaptationSet");

    const auto& video_reps = manifest.adaptation_sets[video_set].representations;
    const auto video_index = choose_representation(video_reps, video_selector);
    plan.video.adaptation_set = video_set;
    plan.video.representation = video_index;
    plan.video.url = resolve_url(video_reps[video_index].initialization_url, manifest_url);

    for (std::size_t i = 0; i < manifest.adaptation_sets.size(); ++i) {
        if (i == video_set) continue;
        const auto& set = manifest.adaptation_sets[i];
        const bool audio = set.content_type == "audio" ||
                           set.mime_type.rfind("audio/", 0) == 0 ||
                           is_audio_codec(set.codecs);
        if (!audio) continue;
        const auto audio_index = choose_representation(set.representations, audio_selector);
        plan.audio.adaptation_set = i;
        plan.audio.representation = audio_index;
        plan.audio.url = resolve_url(set.representations[audio_index].initialization_url,
                                     manifest_url);
        return plan;
    }
    plan.note = "selected representation is muxed; no separate audio track";
    return plan;
}

std::string dash_segment_url(const DashRepresentation& rep,
                             std::uint64_t number) {
    return expand_template(rep.media_url_template, rep, number, 0);
}

}  // namespace falcon::protocols
