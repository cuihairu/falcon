/**
 * @file market_permissions.cpp
 * @brief Permission store: JSON persistence + coverage check.
 */

#include <falcon/drives/market_permissions.hpp>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

namespace falcon::drives {
namespace {

namespace fs = std::filesystem;
using json = nlohmann::json;

void normalize(std::vector<std::string>& permissions) {
    std::sort(permissions.begin(), permissions.end());
    permissions.erase(std::unique(permissions.begin(), permissions.end()),
                      permissions.end());
}

bool covers(const std::vector<std::string>& granted,
            const std::vector<std::string>& requested) {
    return std::all_of(requested.begin(), requested.end(),
                       [&](const std::string& perm) {
                           return std::find(granted.begin(), granted.end(),
                                            perm) != granted.end();
                       });
}

} // namespace

MarketPermissionStore::MarketPermissionStore(std::string path)
    : path_(std::move(path)) {
    std::ifstream in(path_);
    if (!in) return;  // missing file == no grants

    json doc;
    try {
        doc = json::parse(in);
    } catch (const json::exception&) {
        return;  // malformed file == no grants, never a silent allow-list
    }
    if (!doc.is_array()) return;

    for (const auto& item : doc) {
        if (!item.is_object()) continue;
        try {
            PermissionGrant grant;
            grant.plugin = item.value("plugin", "");
            grant.publisher_id = item.value("publisher_id", "");
            if (item.contains("permissions") && item["permissions"].is_array()) {
                for (const auto& perm : item["permissions"]) {
                    if (perm.is_string()) grant.permissions.push_back(perm.get<std::string>());
                }
            }
            if (!grant.plugin.empty()) {
                normalize(grant.permissions);
                grants_.push_back(std::move(grant));
            }
        } catch (const json::exception&) {
            // Skip malformed entries; a damaged row must not poison the rest.
        }
    }
}

bool MarketPermissionStore::approved(
    const std::string& plugin, const std::string& publisher_id,
    const std::vector<std::string>& permissions) const {
    if (permissions.empty()) return true;
    for (const auto& grant : grants_) {
        if (grant.plugin == plugin && grant.publisher_id == publisher_id &&
            covers(grant.permissions, permissions)) {
            return true;
        }
    }
    return false;
}

bool MarketPermissionStore::approve(const std::string& plugin,
                                    const std::string& publisher_id,
                                    std::vector<std::string> permissions) {
    if (plugin.empty()) return false;
    normalize(permissions);
    auto it = std::find_if(grants_.begin(), grants_.end(),
                           [&](const PermissionGrant& grant) {
                               return grant.plugin == plugin;
                           });
    if (it != grants_.end()) {
        it->publisher_id = publisher_id;
        it->permissions = std::move(permissions);
    } else {
        grants_.push_back(PermissionGrant{plugin, publisher_id, std::move(permissions)});
    }
    return save();
}

bool MarketPermissionStore::revoke(const std::string& plugin) {
    const auto it = std::find_if(grants_.begin(), grants_.end(),
                                 [&](const PermissionGrant& grant) {
                                     return grant.plugin == plugin;
                                 });
    if (it == grants_.end()) return false;
    grants_.erase(it);
    return save();
}

std::vector<PermissionGrant> MarketPermissionStore::grants() const {
    return grants_;
}

bool MarketPermissionStore::save() const {
    json arr = json::array();
    for (const auto& grant : grants_) {
        arr.push_back(json{{"plugin", grant.plugin},
                           {"publisher_id", grant.publisher_id},
                           {"permissions", grant.permissions}});
    }

    std::error_code ec;
    const fs::path parent = fs::path(path_).parent_path();
    if (!parent.empty()) fs::create_directories(parent, ec);

    // Write next to the live file then rename, so a crash mid-write leaves
    // the previous grant set intact instead of a half-written allow-list.
    const std::string tmp = path_ + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) return false;
        out << arr.dump();
        if (!out) return false;
    }
    fs::rename(tmp, path_, ec);
    if (ec) {
        // Windows cannot rename over an existing destination; fall back to a
        // copy + delete of the staging file instead.
        std::error_code copy_ec;
        fs::copy_file(tmp, path_, fs::copy_options::overwrite_existing, copy_ec);
        if (copy_ec) {
            fs::remove(tmp, copy_ec);
            return false;
        }
        fs::remove(tmp, copy_ec);
    }
    return true;
}

} // namespace falcon::drives
