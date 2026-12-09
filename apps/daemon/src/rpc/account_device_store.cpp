/**
 * @file account_device_store.cpp
 * @brief 本机已绑定设备表（ACC-SRV-006）实现。
 *
 * @author Falcon Team
 * @date 2026-12-10
 */

#include "account_device_store.hpp"

#include <nlohmann/json.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>

namespace falcon::daemon::rpc {

namespace {

using json = nlohmann::json;

std::int64_t system_now()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

json device_to_json(const BoundAccountDevice& d)
{
    return json{{"daemon_id", d.daemon_id},
                {"name", d.name},
                {"user_falcon_id", d.user_falcon_id},
                {"bound_at", d.bound_at}};
}

} // namespace

AccountDeviceStore::AccountDeviceStore(std::string store_path,
                                       std::function<std::int64_t()> now)
    : store_path_(std::move(store_path)),
      now_(now ? std::move(now) : std::function<std::int64_t()>(system_now))
{
    load();
}

AccountDeviceStore::~AccountDeviceStore() = default;

void AccountDeviceStore::load()
{
    std::lock_guard<std::mutex> lock(mutex_);
    devices_.clear();
    std::ifstream in(store_path_);
    if (!in) return;  // 无设备表 = 尚无绑定
    try {
        json doc = json::parse(in);
        if (!doc.is_object() || !doc.contains("devices") ||
            !doc["devices"].is_array()) {
            return;  // 形状不符按空表处理（损坏文件不致命）
        }
        for (const auto& item : doc["devices"]) {
            if (!item.is_object()) continue;
            BoundAccountDevice d;
            d.daemon_id = item.value("daemon_id", "");
            d.name = item.value("name", "");
            d.user_falcon_id = item.value("user_falcon_id", "");
            d.bound_at = item.value("bound_at", std::int64_t{0});
            if (valid_id(d.daemon_id)) devices_.push_back(std::move(d));
        }
    } catch (const json::exception&) {
        devices_.clear();  // 半截 JSON 同样按空表
    }
}

void AccountDeviceStore::save_locked()
{
    const std::filesystem::path path(store_path_);
    if (path.has_parent_path()) {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
    }
    json doc{{"version", 1}, {"devices", json::array()}};
    for (const auto& d : devices_) {
        doc["devices"].push_back(device_to_json(d));
    }
    std::ofstream out(store_path_, std::ofstream::trunc);
    if (!out) return;  // 落盘失败保留内存态（下次变更再试）
    out << doc.dump(2);
}

bool AccountDeviceStore::valid_id(const std::string& id)
{
    if (id.size() != 64) return false;
    for (const char c : id) {
        const bool hex = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
        if (!hex) return false;
    }
    return true;
}

BoundAccountDevice AccountDeviceStore::bind(const std::string& daemon_id,
                                            const std::string& name,
                                            const std::string& user_falcon_id)
{
    BoundAccountDevice stored;
    stored.daemon_id = daemon_id;
    stored.name = name;
    stored.user_falcon_id = user_falcon_id;
    stored.bound_at = now_();
    if (!valid_id(daemon_id)) {
        return stored;  // 调用方已校验；非法 id 不入表
    }
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& d : devices_) {
        if (d.daemon_id != daemon_id) continue;
        stored.bound_at = d.bound_at;  // 幂等重绑：保留首次绑定时刻
        if (!name.empty()) d.name = name;
        if (!user_falcon_id.empty()) d.user_falcon_id = user_falcon_id;
        save_locked();
        return d;
    }
    devices_.push_back(stored);
    save_locked();
    return stored;
}

bool AccountDeviceStore::unbind(const std::string& daemon_id)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = devices_.begin(); it != devices_.end(); ++it) {
        if (it->daemon_id != daemon_id) continue;
        devices_.erase(it);
        save_locked();
        return true;
    }
    return false;
}

bool AccountDeviceStore::contains(const std::string& daemon_id) const
{
    if (daemon_id.empty()) return false;
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& d : devices_) {
        if (d.daemon_id == daemon_id) return true;
    }
    return false;
}

std::vector<BoundAccountDevice> AccountDeviceStore::devices() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    return devices_;
}

} // namespace falcon::daemon::rpc
