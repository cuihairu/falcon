/**
 * @file completed_file_policy.cpp
 * @brief UI-UX-003 completed-file policy implementation
 */

#include "completed_file_policy.hpp"

#include <algorithm>
#include <cctype>

namespace falcon::desktop::completed_file_policy {
namespace {

std::string lower(std::string value)
{
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return value;
}

std::size_t last_separator(const std::string& path)
{
    return path.find_last_of("/\\");
}

bool ends_with(const std::string& value, const std::string& suffix)
{
    return value.size() >= suffix.size() &&
           value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool same_file_name(const std::string& a, const std::string& b)
{
#if defined(_WIN32)
    return lower(a) == lower(b);
#else
    return a == b;
#endif
}

} // namespace

std::string basename(const std::string& path)
{
    const auto pos = last_separator(path);
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

std::string parent_name(const std::string& path)
{
    const auto end = last_separator(path);
    if (end == std::string::npos) return {};
    const auto start = end > 0 ? last_separator(path.substr(0, end))
                               : std::string::npos;
    if (start == std::string::npos) {
        return path.substr(0, end);
    }
    return path.substr(start + 1, end - start - 1);
}

std::string folder_of(const std::string& path)
{
    const auto pos = last_separator(path);
    if (pos == std::string::npos) return ".";
    return pos == 0 ? "/" : path.substr(0, pos);
}

std::string display_name(const std::string& path,
                         const std::vector<std::string>& all_paths)
{
    const std::string name = basename(path);
    const std::string parent = parent_name(path);
    if (parent.empty()) return name;
    const bool duplicate = std::any_of(all_paths.begin(), all_paths.end(),
                                       [&](const std::string& candidate) {
                                           return candidate != path &&
                                                  same_file_name(basename(candidate), name);
                                       });
    return duplicate ? (parent + "/" + name) : name;
}

Kind kind_of(const std::string& filename)
{
    const std::string lowered = lower(basename(filename));
    // 多段扩展名优先于单段；分卷压缩包与 tar.* 必须命中压缩包分类
    static const char* kArchives[] = {
        ".tar.gz", ".tar.bz2", ".tar.xz", ".tar.zst", ".tar.lz4",
        ".zip.001", ".7z.001", ".rar.part01", ".zst", ".tar", ".tgz",
        ".tbz2", ".txz", ".zip", ".rar", ".7z", ".gz", ".bz2", ".xz",
        ".cab", ".arj", ".lz4", ".z", ".zipx"};
    for (const char* suffix : kArchives) {
        if (ends_with(lowered, suffix)) return Kind::Archive;
    }
    static const char* kDiskImages[] = {
        ".iso", ".img", ".vhd", ".vhdx", ".vmdk", ".qcow2", ".bin.cue", ".cue"};
    for (const char* suffix : kDiskImages) {
        if (ends_with(lowered, suffix)) return Kind::DiskImage;
    }
    static const char* kVideo[] = {
        ".mp4", ".mkv", ".avi", ".mov", ".wmv", ".flv", ".ts",
        ".m3u8", ".webm", ".rmvb", ".mpg", ".m4v"};
    for (const char* suffix : kVideo) {
        if (ends_with(lowered, suffix)) return Kind::Video;
    }
    static const char* kSoftware[] = {
        ".exe", ".msi", ".dmg", ".pkg", ".deb", ".rpm", ".apk", ".appimage"};
    for (const char* suffix : kSoftware) {
        if (ends_with(lowered, suffix)) return Kind::Software;
    }
    static const char* kMusic[] = {
        ".mp3", ".flac", ".aac", ".wav", ".ogg", ".m4a", ".ape", ".wma"};
    for (const char* suffix : kMusic) {
        if (ends_with(lowered, suffix)) return Kind::Music;
    }
    static const char* kImage[] = {
        ".jpg", ".jpeg", ".png", ".gif", ".webp", ".psd",
        ".svg", ".bmp", ".heic", ".tiff"};
    for (const char* suffix : kImage) {
        if (ends_with(lowered, suffix)) return Kind::Image;
    }
    return Kind::Docs;
}

const char* kind_label(Kind kind)
{
    switch (kind) {
    case Kind::Video: return "片库";
    case Kind::Software: return "软件库";
    case Kind::Music: return "音乐";
    case Kind::Image: return "图片";
    case Kind::Archive: return "压缩包";
    case Kind::DiskImage: return "镜像";
    default: return "资料";
    }
}

bool is_archive(const std::string& filename)
{
    return kind_of(filename) == Kind::Archive;
}

bool is_disk_image(const std::string& filename)
{
    return kind_of(filename) == Kind::DiskImage;
}

} // namespace falcon::desktop::completed_file_policy
