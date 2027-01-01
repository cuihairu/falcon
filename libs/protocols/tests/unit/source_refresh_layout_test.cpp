// Tests for SegmentDownloader's require_existing_layout guard used by URL
// refresh: incompatible saved layouts must be preserved, never silently reset.

#include <falcon/protocols/segment_downloader.hpp>
#include <falcon/exceptions.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>
#include <string>

namespace {

namespace fs = std::filesystem;

class LayoutTempDir {
public:
    LayoutTempDir() {
        static const std::uint64_t seed = [] {
            std::random_device rd;
            return static_cast<std::uint64_t>(rd()) << 32 |
                   static_cast<std::uint64_t>(rd());
        }();
        static std::uint64_t counter = 0;
        path_ = fs::temp_directory_path() /
                ("falcon-refresh-layout-" + std::to_string(seed) + "-" +
                 std::to_string(counter++));
        fs::create_directories(path_);
    }
    ~LayoutTempDir() {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    LayoutTempDir(const LayoutTempDir&) = delete;
    LayoutTempDir& operator=(const LayoutTempDir&) = delete;
    const fs::path& path() const { return path_; }

private:
    fs::path path_;
};

std::string read_all(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in),
                       std::istreambuf_iterator<char>());
}

void write_all(const std::string& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

falcon::SegmentConfig layout_config(bool require_existing_layout,
                                    const std::string& key) {
    falcon::SegmentConfig config;
    config.num_connections = 1;
    config.resume_version_key = key;
    config.require_existing_layout = require_existing_layout;
    return config;
}

const auto never_download = [](const std::string&, falcon::Bytes, falcon::Bytes,
                               const std::string&, std::atomic<bool>&,
                               std::atomic<falcon::Bytes>&) { return false; };

}  // namespace

TEST(SourceRefreshLayoutTest, ChangedManifestLayoutIsPreserved) {
    LayoutTempDir dir;
    const auto output = (dir.path() / "file.bin").string();
    const auto manifest = output + ".falcon.tmp.segver";
    const auto segment = output + ".falcon.tmp.seg0";
    const std::string saved_manifest = "Falcon-Ranges-1\nold-version\n0 10\n";
    const std::string saved_segment(4, 'a');
    write_all(manifest, saved_manifest);
    write_all(segment, saved_segment);

    falcon::SegmentDownloader downloader(
        10, true, true, "http://host.invalid/file", output,
        layout_config(true, "new-version"), {});
    EXPECT_FALSE(downloader.start(never_download));
    EXPECT_NE(downloader.failure_message().find("Saved range layout changed"),
              std::string::npos);
    EXPECT_EQ(read_all(manifest), saved_manifest);
    EXPECT_EQ(read_all(segment), saved_segment);
}

TEST(SourceRefreshLayoutTest, OversizedSegmentIsPreserved) {
    LayoutTempDir dir;
    const auto output = (dir.path() / "file.bin").string();
    const auto manifest = output + ".falcon.tmp.segver";
    const auto segment = output + ".falcon.tmp.seg0";
    const std::string saved_manifest = "Falcon-Ranges-1\nvalid-version\n0 10\n";
    const std::string oversized_segment(12, 'b');
    write_all(manifest, saved_manifest);
    write_all(segment, oversized_segment);

    falcon::SegmentDownloader downloader(
        10, true, true, "http://host.invalid/file", output,
        layout_config(true, "valid-version"), {});
    EXPECT_FALSE(downloader.start(never_download));
    EXPECT_NE(downloader.failure_message().find("Saved segment exceeds the validated range"),
              std::string::npos);
    EXPECT_EQ(read_all(segment), oversized_segment);
}
