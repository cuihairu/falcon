/**
 * @file trash_store.cpp
 * @brief TrashStore 实现（std::filesystem + nlohmann JSON 原子落盘）
 * @author Falcon Team
 * @date 2026-09-28
 */

#include <falcon/task_files/trash_store.hpp>

#include <falcon/detail/remove_output_file.hpp>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Windows.h>
#endif

namespace falcon {

namespace {

namespace fs = std::filesystem;

constexpr const char* kManifestName = "trash.json";
constexpr int kManifestVersion = 1;

/// 文件名部分（无子路径语义——回收站只存成品文件的平铺副本名）
std::string basename_of(const std::string& path)
{
    const auto pos = path.find_last_of("/\\");
    return pos == std::string::npos ? path : path.substr(pos + 1);
}

/// 回收站内暂存文件名：<id>_<file_name>
std::string trash_file_name(std::uint64_t id, const std::string& file_name)
{
    return std::to_string(id) + "_" + file_name;
}

/// Publish without replacing an existing file, on the same volume or across volumes.
bool move_file(const fs::path& from, const fs::path& to)
{
    std::error_code ec;
    if (!fs::is_regular_file(fs::symlink_status(from, ec)) || ec) {
        return false;
    }
    fs::create_hard_link(from, to, ec);
    if (ec) {
        ec.clear();
        if (!fs::copy_file(from, to, fs::copy_options::none, ec)) {
            return false;
        }
    }
    fs::remove(from, ec);
    if (!ec) {
        return true;
    }
    fs::remove(to, ec);
    return false;
}

/// 恢复目标重名去重：path 已占用时依次尝试 path.1 / path.2 ...（上限 99）
std::optional<fs::path> dedupe_target(const fs::path& target)
{
    for (int i = 0; i < 100; ++i) {
        fs::path candidate = target;
        if (i > 0) {
            candidate += "." + std::to_string(i);
        }
        std::error_code ec;
        const auto status = fs::symlink_status(candidate, ec);
        if (status.type() == fs::file_type::not_found) {
            return candidate;
        }
        if (ec) {
            return std::nullopt;
        }
    }
    return std::nullopt;
}

nlohmann::json entry_to_json(const TrashEntry& e)
{
    nlohmann::json j;
    j["id"] = e.id;
    j["url"] = e.url;
    j["output_path"] = e.output_path;
    j["file_name"] = e.file_name;
    j["total_bytes"] = e.total_bytes;
    j["status"] = e.status;
    j["file_in_trash"] = e.file_in_trash;
    j["trash_file_path"] = e.trash_file_path;
    j["deleted_at"] = e.deleted_at;
    return j;
}

TrashEntry entry_from_json(const nlohmann::json& j)
{
    TrashEntry e;
    e.id = j.value("id", std::uint64_t{0});
    e.url = j.value("url", std::string{});
    e.output_path = j.value("output_path", std::string{});
    e.file_name = j.value("file_name", std::string{});
    e.total_bytes = j.value("total_bytes", std::uint64_t{0});
    e.status = j.value("status", std::string{});
    e.file_in_trash = j.value("file_in_trash", false);
    e.trash_file_path = j.value("trash_file_path", std::string{});
    e.deleted_at = j.value("deleted_at", std::int64_t{0});
    return e;
}

} // namespace

TrashStore::TrashStore(std::string store_dir)
    : store_dir_(std::move(store_dir))
{
    load();
}

void TrashStore::load()
{
    if (store_dir_.empty()) {
        return;
    }
    std::ifstream in(fs::path(store_dir_) / kManifestName);
    if (!in) {
        return; // 首次使用 / 尚无删除记录
    }
    try {
        nlohmann::json root = nlohmann::json::parse(in);
        if (!root.is_object() || root.value("version", 0) != kManifestVersion) {
            return;
        }
        const auto it = root.find("entries");
        if (it == root.end() || !it->is_array()) {
            return;
        }
        std::lock_guard<std::mutex> lock(mutex_);
        entries_.clear();
        for (const auto& item : *it) {
            if (item.is_object()) {
                entries_.push_back(entry_from_json(item));
            }
        }
    } catch (const std::exception&) {
        // 清单损坏按空回收站处理（半成品文件仍可经文件管理器手工取回）
    }
}

bool TrashStore::save_locked() const
{
    const fs::path dir(store_dir_);
    std::error_code ec;
    fs::create_directories(dir, ec);
    if (ec) {
        return false;
    }

    nlohmann::json root;
    root["version"] = kManifestVersion;
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& e : entries_) {
        arr.push_back(entry_to_json(e));
    }
    root["entries"] = std::move(arr);

    const fs::path tmp = dir / (std::string(kManifestName) + ".tmp");
    {
        std::ofstream out(tmp, std::ios::trunc);
        if (!out) {
            return false;
        }
        out << root.dump(2);
        out.flush();
        if (!out) {
            out.close();
            fs::remove(tmp, ec);
            return false;
        }
    }
    const fs::path manifest = dir / kManifestName;
#ifdef _WIN32
    if (!MoveFileExW(tmp.c_str(), manifest.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
    }
#else
    fs::rename(tmp, manifest, ec);
#endif
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    return true;
}

TrashEntry* TrashStore::find_locked(std::uint64_t id)
{
    const auto it = std::find_if(entries_.begin(), entries_.end(),
                                 [id](const TrashEntry& e) { return e.id == id; });
    return it == entries_.end() ? nullptr : &*it;
}

std::vector<TrashEntry> TrashStore::list() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_;
}

std::size_t TrashStore::size() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return entries_.size();
}

bool TrashStore::add(TrashEntry entry, const std::string& move_source)
{
    if (store_dir_.empty()) {
        return false;
    }
    entry.file_name = basename_of(entry.output_path);
    entry.trash_file_path.clear();
    entry.file_in_trash = false;
    // 调用方忘填删除时间时兜底当前时刻（0 会被过期清理立即清除）
    if (entry.deleted_at == 0) {
        entry.deleted_at = std::chrono::duration_cast<std::chrono::seconds>(
                               std::chrono::system_clock::now()
                                   .time_since_epoch())
                               .count();
    }

    if (!move_source.empty()) {
        const fs::path dir(store_dir_);
        std::error_code ec;
        fs::create_directories(dir, ec);
        const fs::path target = dir / trash_file_name(entry.id, entry.file_name);
        if (!move_file(move_source, target)) {
            return false; // 移动失败不入账（文件留在原位，任务已移除可重试）
        }
        entry.file_in_trash = true;
        entry.trash_file_path = target.string();
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto existing = std::find_if(entries_.begin(), entries_.end(),
        [&entry](const TrashEntry& item) { return item.id == entry.id; });
    std::optional<TrashEntry> previous;
    if (existing != entries_.end()) {
        previous = *existing;
        *existing = entry;
    } else {
        entries_.push_back(entry);
    }
    if (!save_locked()) {
        if (previous) {
            *std::find_if(entries_.begin(), entries_.end(),
                [&entry](const TrashEntry& item) { return item.id == entry.id; }) = *previous;
        } else {
            entries_.erase(std::remove_if(entries_.begin(), entries_.end(),
                [&entry](const TrashEntry& item) { return item.id == entry.id; }), entries_.end());
        }
        if (entry.file_in_trash && !entry.trash_file_path.empty()) {
            (void)move_file(entry.trash_file_path, move_source);
        }
        return false;
    }
    return true;
}

std::optional<std::string> TrashStore::restore(std::uint64_t id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    TrashEntry* entry = find_locked(id);
    if (!entry) {
        return std::nullopt;
    }

    std::string restored = entry->output_path;
    if (entry->file_in_trash && !entry->trash_file_path.empty()) {
        const fs::path source(entry->trash_file_path);
        const fs::path target(entry->output_path);
        std::error_code ec;
        if (!target.parent_path().empty()) {
            fs::create_directories(target.parent_path(), ec);
        }
        const auto final_target = ec ? std::nullopt : dedupe_target(target);
        if (!final_target || !move_file(source, *final_target)) {
            return std::nullopt;
        }
        restored = final_target->string();
    }

    const auto index = entry - entries_.data();
    auto saved = *entry;
    entries_.erase(entries_.begin() + index);
    if (!save_locked()) {
        if (saved.file_in_trash && !move_file(restored, saved.trash_file_path)) {
            // Report failure even if the compensating move could not finish.
            // Preserve the actual location for a retry in this session.
            saved.trash_file_path = restored;
        }
        entries_.insert(entries_.begin() + index, std::move(saved));
        return std::nullopt;
    }
    return restored;
}

bool TrashStore::purge(std::uint64_t id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    TrashEntry* entry = find_locked(id);
    if (!entry) {
        return false;
    }
    return purge_locked([id](const auto& e) { return e.id == id; }) == 1;
}

int TrashStore::purge_locked(const std::function<bool(const TrashEntry&)>& matches)
{
    // Persist the selected removals before unlinking anything. An unwritable
    // manifest must leave every file and entry available for retry.
    std::vector<TrashEntry> retained, selected;
    for (const auto& e : entries_) (matches(e) ? selected : retained).push_back(e);
    if (selected.empty()) return 0;
    entries_.swap(retained);
    if (!save_locked()) {
        entries_.swap(retained);
        return 0;
    }
    int removed = 0;
    for (auto& e : selected) {
        if (e.file_in_trash && !falcon::detail::remove_output_file(e.trash_file_path).empty())
            entries_.push_back(std::move(e));
        else ++removed;
    }
    if (static_cast<std::size_t>(removed) != selected.size() && !save_locked()) return 0;
    return removed;
}

int TrashStore::clear()
{
    std::lock_guard<std::mutex> lock(mutex_);
    return purge_locked([](const auto&) { return true; });
}

int TrashStore::purge_expired(int days, std::int64_t now_epoch_seconds)
{
    if (days <= 0) return 0;
    const std::int64_t cutoff = now_epoch_seconds
        - static_cast<std::int64_t>(days) * 24 * 3600;
    std::lock_guard<std::mutex> lock(mutex_);
    return purge_locked([cutoff](const auto& e) { return e.deleted_at <= cutoff; });
}

} // namespace falcon
