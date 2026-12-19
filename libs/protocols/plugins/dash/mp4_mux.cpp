#include "mp4_mux.hpp"

#include <algorithm>
#include <array>
#include <cstring>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <utility>

namespace falcon::protocols {
namespace {

using Bytes = std::vector<std::uint8_t>;

struct BoxRef {
    std::string type;
    std::size_t offset = 0;  // includes the 8-byte header
    std::size_t size = 0;    // whole box size
};

std::uint32_t read_u32(const Bytes& bytes, std::size_t offset) {
    if (offset + 4 > bytes.size()) throw std::runtime_error("Truncated MP4 box");
    return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
           static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::uint64_t read_u64(const Bytes& bytes, std::size_t offset) {
    const auto high = read_u32(bytes, offset);
    const auto low = read_u32(bytes, offset + 4);
    return (static_cast<std::uint64_t>(high) << 32) | low;
}

void write_u32(Bytes& bytes, std::size_t offset, std::uint32_t value) {
    if (offset + 4 > bytes.size()) throw std::runtime_error("Truncated MP4 box");
    bytes[offset] = static_cast<std::uint8_t>(value >> 24);
    bytes[offset + 1] = static_cast<std::uint8_t>(value >> 16);
    bytes[offset + 2] = static_cast<std::uint8_t>(value >> 8);
    bytes[offset + 3] = static_cast<std::uint8_t>(value);
}

std::vector<BoxRef> read_boxes(const Bytes& bytes, std::size_t from, std::size_t to) {
    std::vector<BoxRef> boxes;
    std::size_t offset = from;
    while (offset + 8 <= to) {
        const auto size32 = read_u32(bytes, offset);
        std::size_t header = 8;
        std::size_t size = size32;
        if (size32 == 1) {
            if (offset + 16 > to) throw std::runtime_error("Truncated MP4 large box");
            size = static_cast<std::size_t>(read_u64(bytes, offset + 8));
            header = 16;
        } else if (size32 == 0) {
            size = to - offset;
        }
        if (size < header || offset + size > to) {
            throw std::runtime_error("Invalid MP4 box size");
        }
        std::string type(bytes.begin() + static_cast<std::ptrdiff_t>(offset + 4),
                         bytes.begin() + static_cast<std::ptrdiff_t>(offset + 8));
        boxes.push_back({type, offset, size});
        offset += size;
    }
    if (offset != to) throw std::runtime_error("Trailing bytes in MP4 container");
    return boxes;
}

const BoxRef* find_box(const std::vector<BoxRef>& boxes, const std::string& type) {
    for (const auto& box : boxes) {
        if (box.type == type) return &box;
    }
    return nullptr;
}

std::vector<BoxRef> children(const Bytes& bytes, const BoxRef& parent) {
    const std::size_t header = read_u32(bytes, parent.offset) == 1 ? 16 : 8;
    return read_boxes(bytes, parent.offset + header, parent.offset + parent.size);
}

Bytes slice(const Bytes& bytes, const BoxRef& box) {
    return Bytes(bytes.begin() + static_cast<std::ptrdiff_t>(box.offset),
                 bytes.begin() + static_cast<std::ptrdiff_t>(box.offset + box.size));
}

Bytes make_box(const std::string& type, const Bytes& payload) {
    Bytes result(8 + payload.size());
    write_u32(result, 0, static_cast<std::uint32_t>(result.size()));
    std::memcpy(result.data() + 4, type.data(), 4);
    std::copy(payload.begin(), payload.end(), result.begin() + 8);
    return result;
}

std::uint32_t fullbox_version(const Bytes& box) {
    return box.size() >= 8 ? box[8] : 0;
}

std::uint32_t track_id_from(const Bytes& box, const std::string& type) {
    const auto version = fullbox_version(box);
    const std::size_t offset = type == "tkhd" || type == "mdhd"
                                   ? (8 + (version == 1 ? 20 : 12))
                                   : (8 + 4);
    return read_u32(box, offset);
}

void patch_track_id(Bytes& box, const std::string& type, std::uint32_t track_id) {
    const auto version = fullbox_version(box);
    const std::size_t offset = type == "tkhd" || type == "mdhd"
                                   ? (8 + (version == 1 ? 20 : 12))
                                   : (8 + 4);
    write_u32(box, offset, track_id);
}

struct TrackInit {
    Bytes trak;
    Bytes trex;
    std::uint32_t old_id = 0;
    std::uint32_t new_id = 0;
    std::uint32_t timescale = 1;
};

struct InitInfo {
    Bytes ftyp;
    Bytes mvhd;
    TrackInit track;
};

InitInfo parse_init(const Bytes& init) {
    const auto boxes = read_boxes(init, 0, init.size());
    const auto* ftyp = find_box(boxes, "ftyp");
    const auto* moov = find_box(boxes, "moov");
    if (!ftyp || !moov) throw std::runtime_error("DASH init segment is not fMP4");

    InitInfo info;
    info.ftyp = slice(init, *ftyp);
    const auto moov_children = children(init, *moov);
    const auto* mvhd = find_box(moov_children, "mvhd");
    const auto* trak = find_box(moov_children, "trak");
    const auto* mvex = find_box(moov_children, "mvex");
    if (!mvhd || !trak || !mvex) {
        throw std::runtime_error("DASH init segment lacks mvhd/trak/mvex");
    }
    info.mvhd = slice(init, *mvhd);
    info.track.trak = slice(init, *trak);
    const auto trak_children = children(info.track.trak, BoxRef{"trak", 0, info.track.trak.size()});
    const auto* tkhd = find_box(trak_children, "tkhd");
    const auto* mdia = find_box(trak_children, "mdia");
    if (!tkhd || !mdia) throw std::runtime_error("DASH trak lacks tkhd/mdia");
    info.track.old_id = track_id_from(slice(info.track.trak, *tkhd), "tkhd");

    Bytes mdia_copy = slice(info.track.trak, *mdia);
    const auto mdia_children = children(mdia_copy, BoxRef{"mdia", 0, mdia_copy.size()});
    const auto* mdhd = find_box(mdia_children, "mdhd");
    if (!mdhd) throw std::runtime_error("DASH mdia lacks mdhd");
    const auto mdhd_bytes = slice(mdia_copy, *mdhd);
    const auto mdhd_version = fullbox_version(mdhd_bytes);
    info.track.timescale = read_u32(mdhd_bytes,
                                    8 + (mdhd_version == 1 ? 20 : 12));

    const auto mvex_children = children(init, *mvex);
    const auto* trex = find_box(mvex_children, "trex");
    if (!trex) throw std::runtime_error("DASH mvex lacks trex");
    info.track.trex = slice(init, *trex);
    return info;
}

Bytes build_moov(const InitInfo& video, const InitInfo& audio) {
    Bytes trak_video = video.track.trak;
    Bytes trak_audio = audio.track.trak;
    patch_track_id(trak_video, "tkhd", video.track.new_id);
    patch_track_id(trak_audio, "tkhd", audio.track.new_id);

    Bytes trex_video = video.track.trex;
    Bytes trex_audio = audio.track.trex;
    patch_track_id(trex_video, "trex", video.track.new_id);
    patch_track_id(trex_audio, "trex", audio.track.new_id);

    Bytes mvex_payload = trex_video;
    mvex_payload.insert(mvex_payload.end(), trex_audio.begin(), trex_audio.end());
    Bytes moov_payload = video.mvhd;
    moov_payload.insert(moov_payload.end(), trak_video.begin(), trak_video.end());
    moov_payload.insert(moov_payload.end(), trak_audio.begin(), trak_audio.end());
    const auto mvex = make_box("mvex", mvex_payload);
    moov_payload.insert(moov_payload.end(), mvex.begin(), mvex.end());
    return make_box("moov", moov_payload);
}

struct MediaSegment {
    Bytes moof;
    Bytes mdat;
    double time = 0;
    std::size_t order = 0;
};

std::vector<MediaSegment> parse_media_segment(
    const Bytes& segment, const std::unordered_map<std::uint32_t, std::uint32_t>& remap,
    std::uint32_t timescale, std::size_t& order) {
    const auto boxes = read_boxes(segment, 0, segment.size());
    const auto* moof = find_box(boxes, "moof");
    const auto* mdat = find_box(boxes, "mdat");
    if (!moof || !mdat) throw std::runtime_error("DASH media segment lacks moof/mdat");

    Bytes moof_copy = slice(segment, *moof);
    const auto moof_children = children(moof_copy, BoxRef{"moof", 0, moof_copy.size()});
    const auto* traf = find_box(moof_children, "traf");
    if (!traf) throw std::runtime_error("DASH moof lacks traf");
    const auto traf_children = children(moof_copy, *traf);
    const auto* tfhd = find_box(traf_children, "tfhd");
    if (!tfhd) throw std::runtime_error("DASH traf lacks tfhd");

    Bytes tfhd_copy = slice(moof_copy, *tfhd);
    if (tfhd_copy.size() < 12) throw std::runtime_error("Truncated DASH tfhd");
    const auto flags = ((static_cast<std::uint32_t>(tfhd_copy[9]) << 16) |
                        (static_cast<std::uint32_t>(tfhd_copy[10]) << 8) |
                        static_cast<std::uint32_t>(tfhd_copy[11])) &
                       0xffffffu;
    if ((flags & 0x020000u) == 0) {
        throw std::runtime_error("DASH segment uses absolute sample offsets; remux unsupported");
    }
    const auto old_id = track_id_from(tfhd_copy, "tfhd");
    const auto mapped = remap.find(old_id);
    if (mapped == remap.end()) throw std::runtime_error("DASH segment has unknown track ID");
    patch_track_id(tfhd_copy, "tfhd", mapped->second);
    std::copy(tfhd_copy.begin(), tfhd_copy.end(),
              moof_copy.begin() + static_cast<std::ptrdiff_t>(tfhd->offset));

    double time = 0;
    const auto* tfdt = find_box(traf_children, "tfdt");
    if (tfdt) {
        const auto tfdt_bytes = slice(moof_copy, *tfdt);
        const auto version = fullbox_version(tfdt_bytes);
        const auto base = version == 1 ? read_u64(tfdt_bytes, 8 + 4)
                                       : read_u32(tfdt_bytes, 8 + 4);
        time = static_cast<double>(base) / static_cast<double>(timescale == 0 ? 1 : timescale);
    }
    return {{std::move(moof_copy), slice(segment, *mdat), time, order++}};
}

void append_track(std::vector<MediaSegment>& all, const std::vector<Bytes>& segments,
                  const std::unordered_map<std::uint32_t, std::uint32_t>& remap,
                  std::uint32_t timescale, std::size_t& order) {
    for (const auto& segment : segments) {
        auto parsed = parse_media_segment(segment, remap, timescale, order);
        all.insert(all.end(), std::make_move_iterator(parsed.begin()),
                   std::make_move_iterator(parsed.end()));
    }
}

}  // namespace

Bytes mux_dash_fmp4(const Bytes& video_init,
                    const std::vector<Bytes>& video_segments,
                    const Bytes& audio_init,
                    const std::vector<Bytes>& audio_segments) {
    if (video_segments.empty()) throw std::runtime_error("DASH video has no segments");
    auto video = parse_init(video_init);
    std::size_t order = 0;

    if (audio_segments.empty()) {
        const std::unordered_map<std::uint32_t, std::uint32_t> identity_remap{
            {video.track.old_id, video.track.old_id}};
        std::vector<MediaSegment> timeline;
        append_track(timeline, video_segments, identity_remap, video.track.timescale, order);
        Bytes result = video_init;
        for (const auto& segment : timeline) {
            result.insert(result.end(), segment.moof.begin(), segment.moof.end());
            result.insert(result.end(), segment.mdat.begin(), segment.mdat.end());
        }
        return result;
    }

    auto audio = parse_init(audio_init);
    video.track.new_id = 1;
    audio.track.new_id = 2;
    const std::unordered_map<std::uint32_t, std::uint32_t> video_remap{
        {video.track.old_id, video.track.new_id}};
    const std::unordered_map<std::uint32_t, std::uint32_t> audio_remap{
        {audio.track.old_id, audio.track.new_id}};

    std::vector<MediaSegment> timeline;
    append_track(timeline, video_segments, video_remap, video.track.timescale, order);
    append_track(timeline, audio_segments, audio_remap, audio.track.timescale, order);
    std::stable_sort(timeline.begin(), timeline.end(),
                     [](const MediaSegment& lhs, const MediaSegment& rhs) {
                         if (lhs.time != rhs.time) return lhs.time < rhs.time;
                         return lhs.order < rhs.order;
                     });

    Bytes result = video.ftyp;
    const auto moov = build_moov(video, audio);
    result.insert(result.end(), moov.begin(), moov.end());
    for (const auto& segment : timeline) {
        result.insert(result.end(), segment.moof.begin(), segment.moof.end());
        result.insert(result.end(), segment.mdat.begin(), segment.mdat.end());
    }
    return result;
}

}  // namespace falcon::protocols
