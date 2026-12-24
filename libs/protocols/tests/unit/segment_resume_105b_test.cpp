#include <falcon/protocols/segment_downloader.hpp>

#include <gtest/gtest.h>
#include <limits>

#include <atomic>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace {

using namespace falcon;

std::string body_pattern(size_t n) {
    std::string s(n, '\0');
    for (size_t i = 0; i < n; ++i) s[i] = static_cast<char>((i * 17 + 5) & 0xff);
    return s;
}

std::string read_bin(const std::string& p) {
    std::ifstream in(p, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), {});
}

void write_file(const std::string& p, const std::string& bytes) {
    std::ofstream out(p, std::ios::binary | std::ios::trunc);
    out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

SegmentConfig make_cfg() {
    SegmentConfig c;
    c.num_connections = 4;
    c.min_segment_size = 128 * 1024;
    c.min_file_size = 64 * 1024;
    c.adaptive_sizing = false;
    c.max_retries = 2;
    c.resume_version_key = "strong-etag-105b";
    return c;
}

} // namespace

TEST(SegmentResumeContract105bTest, RestartFetchesOnlyMissingIntervalsWithoutOverestimating) {
    const size_t kSeg = 256 * 1024;
    const std::string body = body_pattern(4 * kSeg);
    const auto base = std::filesystem::temp_directory_path() /
        ("falcon-105b-a-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string seg_base = base.string();
    const std::string merged = (base.parent_path() / (base.filename().string() + ".merged")).string();

    // pre-fill segment files: seg0 complete, seg1 only 60 KiB written (shorter than 256 KiB segment), seg2 missing, seg3 oversized corrupt
    auto cfg = make_cfg();
    write_file(seg_base + ".falcon.tmp.seg0", body.substr(0, kSeg));
    write_file(seg_base + ".falcon.tmp.seg1", body.substr(kSeg, 60 * 1024));
    write_file(seg_base + ".falcon.tmp.seg3", std::string(kSeg + 500, 'x'));

    std::atomic<bool> first_seen{false};
    std::atomic<Bytes> first_progress{0};
    std::mutex m;
    std::vector<std::pair<Bytes, Bytes>> requested;

    SegmentDownloader dl(body.size(), true, true, "http://local/test", seg_base, cfg,
        [&](Bytes d, Bytes, BytesPerSecond) {
            bool expected = false;
            if (first_seen.compare_exchange_strong(expected, true)) first_progress.store(d);
        }, merged);

    const bool ok = dl.start([&](const std::string&, Bytes start, Bytes end,
                                const std::string& out, std::atomic<bool>& cancelled,
                                std::atomic<Bytes>&) {
        if (cancelled.load()) return false;
        {
            std::lock_guard<std::mutex> lk(m);
            requested.emplace_back(start, end);
        }
        // end is inclusive: slice [start, end] from body and append to segment file
        const auto slice = body.substr(start, end - start + 1);
        std::ofstream f(out, std::ios::binary | std::ios::app);
        f.write(slice.data(), static_cast<std::streamsize>(slice.size()));
        return f.good();
    });
    ASSERT_TRUE(ok);
    EXPECT_EQ(first_progress.load(), kSeg + 60 * 1024)
        << "initial progress must equal actual bytes on disk, not segment lengths";
    EXPECT_EQ(read_bin(merged), body);

    bool seg0_requested = false, seg1_suffix_requested = false, seg3_from_zero = false;
    {
        std::lock_guard<std::mutex> lk(m);
        for (const auto& [s, e] : requested) {
            if (s < kSeg) seg0_requested = true;
            if (s == kSeg + 60 * 1024) seg1_suffix_requested = true;
            if (s == 3 * kSeg) seg3_from_zero = true;
        }
    }
    EXPECT_FALSE(seg0_requested) << "completed segment 0 was re-requested";
    EXPECT_TRUE(seg1_suffix_requested) << "partial segment 1 did not resume from byte 60 KiB";
    EXPECT_TRUE(seg3_from_zero) << "oversized corrupted segment 3 was not restarted from 0";

    std::error_code ec;
    std::filesystem::remove(merged, ec);
    std::filesystem::remove_all(seg_base + ".falcon.tmp.seg0", ec);
}

TEST(SegmentResumeContract105bTest, VersionMismatchDiscardsAllPriorSegmentFiles) {
    const size_t kSeg = 256 * 1024;
    const std::string body = body_pattern(4 * kSeg);
    const auto base = std::filesystem::temp_directory_path() /
        ("falcon-105b-v-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    const std::string seg_base = base.string();
    const std::string merged = (base.parent_path() / (base.filename().string() + ".merged")).string();
    auto cfg = make_cfg();

    write_file(seg_base + ".falcon.tmp.seg0", body.substr(0, kSeg));
    {
        std::ofstream vf(seg_base + ".falcon.tmp.segver", std::ios::trunc);
        vf << "old-etag-other-content\n";
    }

    std::atomic<Bytes> first_progress{std::numeric_limits<Bytes>::max()};
    SegmentDownloader dl(body.size(), true, true, "http://local/test", seg_base, cfg,
        [&](Bytes d, Bytes, BytesPerSecond) {
            Bytes cur = first_progress.load();
            while (d < cur) {
                if (first_progress.compare_exchange_weak(cur, d)) break;
            }
        }, merged);

    const bool ok = dl.start([&](const std::string&, Bytes start, Bytes end,
                                const std::string& out, std::atomic<bool>&,
                                std::atomic<Bytes>&) {
        std::ofstream f(out, std::ios::binary | std::ios::app);
        const auto slice = body.substr(start, end - start + 1);
        f.write(slice.data(), static_cast<std::streamsize>(slice.size()));
        return f.good();
    });
    ASSERT_TRUE(ok);
    EXPECT_EQ(first_progress.load(), 0u);
    EXPECT_EQ(read_bin(merged), body);

    std::error_code ec;
    std::filesystem::remove(merged, ec);
}
