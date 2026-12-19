/**
 * @file dash_plugin_test.cpp
 * @brief DASH MPD 解析、轨道选择、fMP4 双轨合并与失败收口测试
 */

#include <gtest/gtest.h>

#include "dash_manifest.hpp"
#include "dash_plugin.hpp"
#include "mp4_mux.hpp"

#include <falcon/protocol_registry.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

using Bytes = std::vector<std::uint8_t>;
using falcon::ProtocolRegistry;
using falcon::TransferEvent;
using falcon::TransferEventEmitter;
using falcon::TransferEventSink;
using falcon::TransferSessionParameters;
using falcon::TransferWriteBarrier;
using falcon::protocols::DashHandler;

namespace {

void put_u32(Bytes& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void put_u32_at(Bytes& out, std::size_t offset, std::uint32_t value) {
    out[offset] = static_cast<std::uint8_t>(value >> 24);
    out[offset + 1] = static_cast<std::uint8_t>(value >> 16);
    out[offset + 2] = static_cast<std::uint8_t>(value >> 8);
    out[offset + 3] = static_cast<std::uint8_t>(value);
}

std::uint32_t read_u32(const Bytes& bytes, std::size_t offset) {
    return (static_cast<std::uint32_t>(bytes[offset]) << 24) |
           (static_cast<std::uint32_t>(bytes[offset + 1]) << 16) |
           (static_cast<std::uint32_t>(bytes[offset + 2]) << 8) |
           static_cast<std::uint32_t>(bytes[offset + 3]);
}

std::vector<std::pair<std::string, Bytes>> child_boxes(const Bytes& payload) {
    std::vector<std::pair<std::string, Bytes>> result;
    std::size_t offset = 0;
    while (offset + 8 <= payload.size()) {
        const auto size = read_u32(payload, offset);
        if (size < 8 || offset + size > payload.size()) break;
        const std::string type(payload.begin() + static_cast<std::ptrdiff_t>(offset + 4),
                               payload.begin() + static_cast<std::ptrdiff_t>(offset + 8));
        result.emplace_back(type, Bytes(
            payload.begin() + static_cast<std::ptrdiff_t>(offset + 8),
            payload.begin() + static_cast<std::ptrdiff_t>(offset + size)));
        offset += size;
    }
    return result;
}

std::pair<std::uint32_t, std::uint64_t> moof_timeline(const Bytes& moof_payload) {
    for (const auto& [traf_type, traf_payload] : child_boxes(moof_payload)) {
        if (traf_type != "traf") continue;
        std::uint32_t track_id = 0;
        std::uint64_t decode_time = 0;
        for (const auto& [type, box] : child_boxes(traf_payload)) {
            // child_boxes 返回的是去掉 8 字节 box 头后的 payload。
            if (type == "tfhd" && box.size() >= 8) track_id = read_u32(box, 4);
            if (type == "tfdt" && box.size() >= 8) {
                decode_time = box[0] == 1
                    ? ((static_cast<std::uint64_t>(read_u32(box, 4)) << 32) |
                       read_u32(box, 8))
                    : read_u32(box, 4);
            }
        }
        if (track_id != 0) return {track_id, decode_time};
    }
    return {};
}

Bytes make_box(const std::string& type, const Bytes& payload) {
    Bytes result;
    put_u32(result, static_cast<std::uint32_t>(8 + payload.size()));
    result.insert(result.end(), type.begin(), type.end());
    result.insert(result.end(), payload.begin(), payload.end());
    return result;
}

Bytes make_full_box(const std::string& type, std::uint32_t flags,
                    const Bytes& payload) {
    Bytes body;
    body.push_back(0);  // version
    body.push_back(static_cast<std::uint8_t>(flags >> 16));
    body.push_back(static_cast<std::uint8_t>(flags >> 8));
    body.push_back(static_cast<std::uint8_t>(flags));
    body.insert(body.end(), payload.begin(), payload.end());
    return make_box(type, body);
}

Bytes make_init(std::uint32_t track_id, std::uint32_t timescale) {
    Bytes ftyp_payload{'i', 's', 'o', 'm', 0, 0, 0, 0, 'i', 's', 'o', 'm'};
    Bytes mvhd_payload(100, 0);
    put_u32_at(mvhd_payload, 8, 1000);   // timescale
    put_u32_at(mvhd_payload, 12, 4000);  // duration placeholder

    // Field offsets inside the FullBox payload (before version+flags are prepended).
    Bytes tkhd_payload(84, 0);
    put_u32_at(tkhd_payload, 8, track_id);
    Bytes mdhd_payload(24, 0);
    put_u32_at(mdhd_payload, 8, timescale);
    Bytes tkhd_full = make_full_box("tkhd", 3, tkhd_payload);
    Bytes mdhd_full = make_full_box("mdhd", 0, mdhd_payload);

    Bytes mdia = make_box("mdia", mdhd_full);
    Bytes trak = make_box("trak", [&] {
        Bytes payload = tkhd_full;
        payload.insert(payload.end(), mdia.begin(), mdia.end());
        return payload;
    }());

    Bytes trex_payload;
    put_u32(trex_payload, track_id);
    put_u32(trex_payload, 1);
    trex_payload.resize(24, 0);
    const auto trex = make_full_box("trex", 0, trex_payload);

    Bytes mvex = make_box("mvex", trex);
    Bytes moov = make_box("moov", [&] {
        Bytes payload = make_full_box("mvhd", 0, mvhd_payload);
        payload.insert(payload.end(), trak.begin(), trak.end());
        payload.insert(payload.end(), mvex.begin(), mvex.end());
        return payload;
    }());

    Bytes result = make_box("ftyp", ftyp_payload);
    result.insert(result.end(), moov.begin(), moov.end());
    return result;
}

Bytes make_segment(std::uint32_t track_id, std::uint32_t decode_time,
                   const std::string& payload, bool default_base_is_moof = true) {
    Bytes tfhd_payload;
    put_u32(tfhd_payload, track_id);
    const auto tfhd = make_full_box("tfhd", default_base_is_moof ? 0x020000u : 0u,
                                    tfhd_payload);
    Bytes tfdt_payload;
    put_u32(tfdt_payload, decode_time);
    const auto tfdt = make_full_box("tfdt", 0, tfdt_payload);
    Bytes traf_payload = tfhd;
    traf_payload.insert(traf_payload.end(), tfdt.begin(), tfdt.end());
    const auto traf = make_box("traf", traf_payload);
    const auto moof = make_box("moof", traf);
    Bytes result = moof;
    const auto mdat = make_box("mdat", Bytes(payload.begin(), payload.end()));
    result.insert(result.end(), mdat.begin(), mdat.end());
    return result;
}

bool ends_with(const std::string& value, const std::string& suffix) {
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::vector<std::pair<std::string, std::string>> top_level_boxes(const Bytes& bytes) {
    std::vector<std::pair<std::string, std::string>> result;
    std::size_t offset = 0;
    while (offset + 8 <= bytes.size()) {
        std::uint32_t size = 0;
        for (int i = 0; i < 4; ++i) size = (size << 8) | bytes[offset + i];
        const std::string type(bytes.begin() + static_cast<std::ptrdiff_t>(offset + 4),
                               bytes.begin() + static_cast<std::ptrdiff_t>(offset + 8));
        result.emplace_back(type, std::string(
            bytes.begin() + static_cast<std::ptrdiff_t>(offset + 8),
            bytes.begin() + static_cast<std::ptrdiff_t>(offset + size)));
        offset += size;
    }
    return result;
}

std::vector<std::string> mdat_payloads(const Bytes& bytes) {
    std::vector<std::string> payloads;
    for (const auto& [type, payload] : top_level_boxes(bytes)) {
        if (type == "mdat") payloads.push_back(payload);
    }
    return payloads;
}

const char* kManifest = R"(
<MPD duration="PT4S">
  <AdaptationSet contentType="video" mimeType="video/mp4" codecs="avc1.64001f">
    <SegmentTemplate initialization="video-init.mp4" media="video-$Number$.m4s"
                      duration="1" timescale="1" startNumber="1"/>
    <Representation id="v-low" bandwidth="1000000" resolution="640x360">
      <SegmentTemplate media="video-low-$Number$.m4s"/>
    </Representation>
    <Representation id="v-high" bandwidth="3000000" resolution="1280x720">
      <SegmentTemplate media="video-high-$Number$.m4s"/>
    </Representation>
  </AdaptationSet>
  <AdaptationSet contentType="audio" mimeType="audio/mp4" codecs="mp4a.40.2">
    <SegmentTemplate initialization="audio-init.mp4" media="audio-$Number$.m4s"
                      duration="1" timescale="1" startNumber="1"/>
    <Representation id="a-stereo" bandwidth="128000"/>
  </AdaptationSet>
</MPD>
)";

}  // namespace

TEST(DashPluginTest, ParsesManifestAndSelectsTracks) {
    const auto manifest = falcon::protocols::parse_dash_manifest(
        kManifest, "https://cdn.example/dash/manifest.mpd");
    ASSERT_EQ(manifest.adaptation_sets.size(), 2u);
    EXPECT_DOUBLE_EQ(manifest.duration_seconds, 4.0);
    ASSERT_EQ(manifest.adaptation_sets[0].representations.size(), 2u);
    EXPECT_EQ(manifest.adaptation_sets[0].representations[0].id, "v-low");

    const auto plan = falcon::protocols::select_dash_tracks(
        manifest, "https://cdn.example/dash/manifest.mpd", "worst", "auto");
    EXPECT_EQ(plan.video.adaptation_set, 0u);
    EXPECT_EQ(plan.video.representation, 0u);
    EXPECT_EQ(plan.video.url, "https://cdn.example/dash/video-init.mp4");
    EXPECT_EQ(plan.audio.adaptation_set, 1u);
    EXPECT_EQ(plan.audio.url, "https://cdn.example/dash/audio-init.mp4");
    EXPECT_EQ(falcon::protocols::dash_segment_url(
                  manifest.adaptation_sets[0].representations[0], 1),
              "https://cdn.example/dash/video-low-1.m4s");

    EXPECT_THROW(falcon::protocols::select_dash_tracks(
                     manifest, "https://cdn.example/dash/manifest.mpd", "missing", "auto"),
                 std::runtime_error);
}

TEST(DashPluginTest, RejectsManifestWithoutVideo) {
    constexpr char body[] =
        R"(<MPD duration="PT2S"><AdaptationSet contentType="audio" mimeType="audio/mp4" codecs="mp4a.40.2">
        <SegmentTemplate initialization="a.mp4" media="a-$Number$.m4s" duration="1" timescale="1"/>
        <Representation id="a" bandwidth="96000"/></AdaptationSet></MPD>)";
    const auto manifest = falcon::protocols::parse_dash_manifest(
        body, "https://cdn.example/a.mpd");
    EXPECT_THROW(falcon::protocols::select_dash_tracks(
                     manifest, "https://cdn.example/a.mpd", "auto", "auto"),
                 std::runtime_error);
}

TEST(DashPluginTest, ProtocolHintRoutesExtensionlessMpd) {
    ProtocolRegistry registry;
    registry.register_handler(std::make_unique<DashHandler>());
    const std::string url = "https://cdn.example/manifest?id=42";
    EXPECT_EQ(registry.get_handler_for_url(url), nullptr);
    auto* chosen = registry.get_handler_for_url(url, "dash");
    ASSERT_NE(chosen, nullptr);
    EXPECT_EQ(chosen->protocol_name(), "dash");
    EXPECT_EQ(registry.get_handler_for_url("https://cdn.example/video.mpd")
                  ->protocol_name(),
              "dash");
}

TEST(DashPluginTest, MuxesVideoAndAudioByMediaTimeline) {
    const auto video_init = make_init(7, 1000);
    const auto audio_init = make_init(9, 1000);
    std::vector<Bytes> video_segments;
    std::vector<Bytes> audio_segments;
    for (std::uint32_t i = 0; i < 4; ++i) {
        video_segments.push_back(make_segment(7, i * 1000, "V" + std::to_string(i)));
        audio_segments.push_back(make_segment(9, i * 1000, "A" + std::to_string(i)));
    }
    const auto merged = falcon::protocols::mux_dash_fmp4(
        video_init, video_segments, audio_init, audio_segments);

    const auto boxes = top_level_boxes(merged);
    ASSERT_GE(boxes.size(), 2u);
    EXPECT_EQ(boxes[0].first, "ftyp");
    EXPECT_EQ(boxes[1].first, "moov");
    const auto payloads = mdat_payloads(merged);
    ASSERT_EQ(payloads.size(), 8u);
    const std::vector<std::string> expected{"V0", "A0", "V1", "A1",
                                            "V2", "A2", "V3", "A3"};
    EXPECT_EQ(payloads, expected);

    // 成品结构：moov 必须包含两条 trak/trex；媒体段按 tfdt 时间线交织，
    // 且 track ID 与 moov 中的 1/2 对应，等价于音画按同一时钟对齐。
    const Bytes moov_payload(boxes[1].second.begin(), boxes[1].second.end());
    const auto moov_children = child_boxes(moov_payload);
    std::size_t trak_count = 0;
    std::size_t trex_count = 0;
    for (const auto& [type, box] : moov_children) {
        if (type == "trak") ++trak_count;
        if (type == "mvex") {
            for (const auto& [child, ignored] : child_boxes(box)) {
                (void)ignored;
                if (child == "trex") ++trex_count;
            }
        }
    }
    EXPECT_EQ(trak_count, 2u);
    EXPECT_EQ(trex_count, 2u);

    std::vector<std::pair<std::uint32_t, std::uint64_t>> timeline;
    for (const auto& [type, payload] : boxes) {
        if (type != "moof") continue;
        const Bytes moof_payload(payload.begin(), payload.end());
        timeline.push_back(moof_timeline(moof_payload));
    }
    ASSERT_EQ(timeline.size(), 8u);
    for (std::size_t i = 0; i < timeline.size(); ++i) {
        EXPECT_EQ(timeline[i].first, i % 2 == 0 ? 1u : 2u);
        EXPECT_EQ(timeline[i].second, static_cast<std::uint64_t>(i / 2) * 1000u);
    }
}

TEST(DashPluginTest, RejectsSegmentsWithAbsoluteSampleOffsets) {
    const auto init = make_init(7, 1000);
    const auto video = make_segment(7, 0, "V0", false);
    EXPECT_THROW(falcon::protocols::mux_dash_fmp4(init, {video}, {}, {}),
                 std::runtime_error);
}

TEST(DashPluginTest, SessionDownloadsSelectedTracksAndPublishesMuxedFile) {
    const auto directory = std::filesystem::temp_directory_path() /
        ("falcon-dash-session-" + std::to_string(std::chrono::steady_clock::now()
            .time_since_epoch().count()));
    std::filesystem::create_directories(directory);
    const auto output = directory / "dash.mp4";
    const auto video_init = make_init(7, 1000);
    const auto audio_init = make_init(9, 1000);
    std::atomic<unsigned> high_video_requests{0};
    std::atomic<unsigned> low_video_requests{0};

    DashHandler handler([&](const std::string& url,
                            const falcon::protocols::DashTransferSession::ChunkSink& sink,
                            const falcon::protocols::DashTransferSession::Cancelled& cancelled) {
        ASSERT_FALSE(cancelled());
        auto respond = [&](const Bytes& body) {
            ASSERT_TRUE(sink(body.data(), body.size()));
        };
        if (url.find("manifest.mpd") != std::string::npos) {
            respond(Bytes(kManifest, kManifest + std::strlen(kManifest)));
        } else if (ends_with(url, "video-init.mp4")) {
            respond(video_init);
        } else if (ends_with(url, "audio-init.mp4")) {
            respond(audio_init);
        } else if (url.find("video-low-") != std::string::npos ||
                   url.find("video-high-") != std::string::npos) {
            const bool high = url.find("video-high-") != std::string::npos;
            const auto marker = high ? std::strlen("video-high-") : std::strlen("video-low-");
            const auto index = url.find(high ? "video-high-" : "video-low-") + marker;
            const auto number = std::stoul(url.substr(index, 1)) - 1;
            if (high) ++high_video_requests;
            else ++low_video_requests;
            respond(make_segment(7, static_cast<std::uint32_t>(number * 1000),
                                 "V" + std::to_string(number)));
        } else if (url.find("audio-") != std::string::npos) {
            const auto index = url.find("audio-") + 6;
            const auto number = std::stoul(url.substr(index, 1)) - 1;
            respond(make_segment(9, static_cast<std::uint32_t>(number * 1000),
                                 "A" + std::to_string(number)));
        } else {
            FAIL() << "unexpected URL: " << url;
        }
    });

    TransferSessionParameters parameters;
    parameters.task = falcon::TaskKey{"dash-test", 12};
    parameters.generation = 5;
    parameters.url = "https://cdn.example/dash/manifest.mpd";
    parameters.output_path = output.string();
    parameters.options.dash_video_quality = "worst";
    auto session = handler.create_session(parameters);
    class Sink final : public TransferEventSink {
    public:
        bool publish(const TransferEvent&) override { return true; }
    } sink;
    TransferEventEmitter events(parameters.task, parameters.generation, sink);
    TransferWriteBarrier writes;
    session->run(events, writes, [] { return false; });

    std::ifstream file(output, std::ios::binary);
    const Bytes published((std::istreambuf_iterator<char>(file)), {});
    const auto payloads = mdat_payloads(published);
    ASSERT_EQ(payloads.size(), 8u);
    EXPECT_EQ(payloads.front(), "V0");
    EXPECT_EQ(payloads.back(), "A3");
    EXPECT_EQ(low_video_requests.load(), 4u);
    EXPECT_EQ(high_video_requests.load(), 0u);
    std::error_code ec;
    std::filesystem::remove_all(directory, ec);
}
