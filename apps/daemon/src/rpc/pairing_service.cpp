/**
 * @file pairing_service.cpp
 * @brief NAS Web 端设备配对服务实现（todo NAS-012）——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "rpc/pairing_service.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

namespace falcon::daemon::rpc {
namespace {

using json = nlohmann::json;

/// 配对码字符表：剔除 0/O/1/I/L 歧义字符（31 个，手抄误读率最低）
constexpr const char* kCodeAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
constexpr int kCodeBodyChars = 10;  // XXXXX-XXXXX

json error(int code, const char* message) {
    return json{{"error", json{{"code", code}, {"message", message}}}};
}

json device_to_json(const PairedDevice& d) {
    return json{{"id", d.id},
                {"name", d.name},
                {"paired_at", d.paired_at}};
}

/// params 约定与 browse 族一致：token 已由 server 剥离，params[0] 起为
/// 业务参数（位置数组）
const json* first_param(const json& params) {
    if (!params.is_array() || params.empty()) return nullptr;
    return &params[0];
}

std::string param_string(const json& params, std::size_t index) {
    if (!params.is_array() || params.size() <= index ||
        !params[index].is_string()) {
        return {};
    }
    return params[index].get<std::string>();
}

} // namespace

std::string make_pairing_code() {
    std::random_device rd;
    // random_device 每次 entropy 抽样直接选字符（码短生命周期短，
    // 不值得为此常驻引擎）
    std::uniform_int_distribution<int> dist(0, 30);
    std::string body;
    body.reserve(kCodeBodyChars);
    for (int i = 0; i < kCodeBodyChars; ++i) {
        body.push_back(kCodeAlphabet[dist(rd)]);
    }
    return "FLCN-" + body.substr(0, 5) + "-" + body.substr(5, 5);
}

std::string normalize_pairing_code(const std::string& input) {
    std::string out;
    out.reserve(input.size());
    for (char c : input) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out.push_back(
                static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
        }
    }
    return out;
}

PairingService::PairingService(std::string store_path, int session_ttl_seconds,
                               std::function<std::int64_t()> now)
    : store_path_(std::move(store_path)),
      ttl_seconds_(session_ttl_seconds > 0 ? session_ttl_seconds : 300),
      now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<
                                std::chrono::seconds>(
                         std::chrono::system_clock::now()
                             .time_since_epoch())
                         .count();
                 }) {
    load();
}

PairingService::~PairingService() = default;

void PairingService::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    devices_.clear();
    std::ifstream in(store_path_);
    if (!in) return;  // 无台账 = 尚无已配对设备
    try {
        json doc = json::parse(in);
        if (!doc.is_object() || !doc.contains("devices") ||
            !doc["devices"].is_array()) {
            return;  // 形状不符按空台账处理（损坏文件不致命）
        }
        for (const auto& item : doc["devices"]) {
            if (!item.is_object()) continue;
            PairedDevice d;
            d.id = item.value("id", "");
            d.name = item.value("name", "");
            d.paired_at = item.value("paired_at", std::int64_t{0});
            if (!d.id.empty()) devices_.push_back(std::move(d));
        }
    } catch (const json::exception&) {
        devices_.clear();  // 半截 JSON 同样按空台账
    }
}

void PairingService::save_locked() {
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
    if (!out) return;  // 落盘失败不入册状态机（下次变更再试）
    out << doc.dump(2);
}

PairingService::Session* PairingService::live_session_locked() {
    if (!session_) return nullptr;
    if (now_() >= session_->expires_at) {
        session_.reset();  // 惰性过期：读路径顺手清扫
        return nullptr;
    }
    return session_.get();
}

nlohmann::json PairingService::start_pairing(const json& params) {
    (void)first_param(params);  // 无业务参数要求，token-only 调用合法
    std::lock_guard<std::mutex> lock(mutex_);
    Session s;
    s.code = make_pairing_code();
    s.created_at = now_();
    s.expires_at = s.created_at + ttl_seconds_;
    session_ = std::make_unique<Session>(std::move(s));
    return json{{"code", session_->code},
                {"expires_at", session_->expires_at},
                {"ttl_seconds", ttl_seconds_}};
}

nlohmann::json PairingService::pair_status(const json& params) {
    (void)params;
    std::lock_guard<std::mutex> lock(mutex_);
    json result{{"devices", json::array()}};
    for (const auto& d : devices_) result["devices"].push_back(device_to_json(d));
    if (const Session* s = live_session_locked()) {
        result["session"] = json{{"code", s->code},
                                 {"expires_at", s->expires_at},
                                 {"remaining_seconds",
                                  s->expires_at - now_()},
                                 {"state", s->confirmed ? "confirmed"
                                                        : "pending"}};
    } else {
        result["session"] = nullptr;
    }
    return result;
}

nlohmann::json PairingService::confirm_pairing(const json& params) {
    const std::string code = param_string(params, 0);
    const std::string name = param_string(params, 1);
    const std::string id = param_string(params, 2);
    if (normalize_pairing_code(code).empty() || name.empty()) {
        return error(-32602, "Invalid params: need pairing code and device name");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Session* s = live_session_locked();
    if (!s) {
        return error(-32000, "配对会话不存在或已过期，请先在 Web 控制台重新发起");
    }
    if (normalize_pairing_code(code) != normalize_pairing_code(s->code)) {
        return error(-32000, "配对码不正确");
    }

    PairedDevice d;
    d.id = id;
    d.name = name;
    d.paired_at = now_();
    if (d.id.empty()) {
        // 对端未携带设备标识：现场生成（nas-peer- + 4 字节随机 hex）
        std::random_device rd;
        std::ostringstream oss;
        oss << "nas-peer-";
        for (int i = 0; i < 4; ++i) {
            oss.width(2);
            oss.fill('0');
            oss << std::hex << (rd() & 0xff);
        }
        d.id = oss.str();
    }
    // 重复 id = 同一设备再次入册：视为改名更新，不重复占行
    auto it = std::find_if(devices_.begin(), devices_.end(),
                           [&](const PairedDevice& e) { return e.id == d.id; });
    json device_json;
    if (it != devices_.end()) {
        it->name = d.name;
        it->paired_at = d.paired_at;
        device_json = device_to_json(*it);
    } else {
        devices_.push_back(d);
        device_json = device_to_json(devices_.back());
    }
    s->confirmed = true;
    save_locked();

    json result{{"paired", true}, {"device", device_json}};
    json devices = json::array();
    for (const auto& e : devices_) devices.push_back(device_to_json(e));
    result["devices"] = devices;
    return result;
}

nlohmann::json PairingService::cancel_pairing(const json& params) {
    (void)params;
    std::lock_guard<std::mutex> lock(mutex_);
    session_.reset();  // 幂等：无会话也是成功
    return json{{"cancelled", true}};
}

nlohmann::json PairingService::remove_device(const json& params) {
    const std::string id = param_string(params, 0);
    if (id.empty()) {
        return error(-32602, "Invalid params: need device id");
    }
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::find_if(devices_.begin(), devices_.end(),
                           [&](const PairedDevice& d) { return d.id == id; });
    if (it == devices_.end()) {
        return error(-32000, "设备不存在");
    }
    devices_.erase(it);
    save_locked();
    json devices = json::array();
    for (const auto& d : devices_) devices.push_back(device_to_json(d));
    return json{{"removed", true}, {"devices", devices}};
}

} // namespace falcon::daemon::rpc
