/**
 * @file pairing_service.cpp
 * @brief NAS Web 端设备配对服务实现（todo NAS-012）——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#include "rpc/pairing_service.hpp"

#include <algorithm>
#include <array>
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

json error(int code, const std::string& message) {
    return json{{"error", json{{"code", code}, {"message", message}}}};
}

json device_to_json(const PairedDevice& d) {
    json out{{"id", d.id},
             {"name", d.name},
             {"paired_at", d.paired_at}};
    if (!d.endpoint.empty()) {
        out["endpoint"] = d.endpoint;
    }
    return out;
}

std::string to_hex(const uint8_t* data, std::size_t len) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 0x0f]);
    }
    return out;
}

/// 严格 hex 解码（长度必须为偶数、字符必须为 hex 位）；失败返回 false
bool hex_to_bytes(const std::string& hex, std::vector<uint8_t>& out) {
    if (hex.size() % 2 != 0) return false;
    out.clear();
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = std::isdigit(static_cast<unsigned char>(hex[i]))
                     ? hex[i] - '0'
                     : (std::tolower(static_cast<unsigned char>(hex[i])) - 'a' + 10);
        int lo = std::isdigit(static_cast<unsigned char>(hex[i + 1]))
                     ? hex[i + 1] - '0'
                     : (std::tolower(static_cast<unsigned char>(hex[i + 1])) - 'a' + 10);
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) return false;
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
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
                 }),
      board_(falcon::net::PairingCodeBoard::Policy{ttl_seconds_, 3}, now_) {
    load();
    std::lock_guard<std::mutex> lock(mutex_);
    resolve_identity_locked();
}

PairingService::~PairingService() = default;

void PairingService::load() {
    std::lock_guard<std::mutex> lock(mutex_);
    devices_.clear();
    std::ifstream in(store_path_);
    if (!in) return;  // 无台账 = 尚无已配对设备
    try {
        json doc = json::parse(in);
        if (!doc.is_object()) {
            return;  // 形状不符按空台账处理（损坏文件不致命）
        }
        if (doc.contains("identity_secret") && doc["identity_secret"].is_string()) {
            identity_seed_hex_ = doc["identity_secret"].get<std::string>();
        }
        if (!doc.contains("devices") || !doc["devices"].is_array()) {
            return;
        }
        for (const auto& item : doc["devices"]) {
            if (!item.is_object()) continue;
            PairedDevice d;
            d.id = item.value("id", "");
            d.name = item.value("name", "");
            d.paired_at = item.value("paired_at", std::int64_t{0});
            d.endpoint = item.value("endpoint", "");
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
    if (!identity_seed_hex_.empty()) {
        doc["identity_secret"] = identity_seed_hex_;
    }
    for (const auto& d : devices_) {
        doc["devices"].push_back(device_to_json(d));
    }
    std::ofstream out(store_path_, std::ofstream::trunc);
    if (!out) return;  // 落盘失败不入册状态机（下次变更再试）
    out << doc.dump(2);
}

void PairingService::resolve_identity_locked() {
    // 首选硬件派生身份（device_id：DMI/SMBIOS 元组 → HKDF → Ed25519）
    falcon::net::DeviceIdentity derived;
    if (falcon::net::derive_device_identity(derived, nullptr)) {
        identity_.public_key = derived.public_key;
        identity_.secret_key = derived.secret_key;
        return;
    }
    // 硬件缺失（VM/容器）：回落台账文件里的随机种子；没有就现场生成
    // 并落盘（重启稳定 = 同一设备身份）
    std::vector<uint8_t> seed;
    if (!identity_seed_hex_.empty() && hex_to_bytes(identity_seed_hex_, seed)
        && seed.size() == falcon::net::kDeviceSecretBytes) {
        falcon::net::DeviceIdentity id;
        std::array<uint8_t, falcon::net::kDeviceSecretBytes> seed_arr{};
        std::copy(seed.begin(), seed.end(), seed_arr.begin());
        if (falcon::net::ed25519_keypair_from_seed(seed_arr, id)) {
            identity_.public_key = id.public_key;
            identity_.secret_key = id.secret_key;
            return;
        }
    }
    std::random_device rd;
    std::array<uint8_t, falcon::net::kDeviceSecretBytes> seed_arr{};
    for (auto& b : seed_arr) {
        b = static_cast<uint8_t>(rd() & 0xff);
    }
    falcon::net::DeviceIdentity id;
    if (!falcon::net::ed25519_keypair_from_seed(seed_arr, id)) {
        return;  // OpenSSL 灾难：identity 留全零，协议面建交换时会失败并显式报错
    }
    identity_.public_key = id.public_key;
    identity_.secret_key = id.secret_key;
    identity_seed_hex_ = to_hex(seed_arr.data(), seed_arr.size());
    save_locked();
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
    // DDC-005：同步挂起应答侧协议交换（SPAKE2 口令 = 本码）。scrypt
    // 拉伸一次 ~60ms，发起会话时的一次性成本。交换自带截止时刻 = 会话 TTL。
    falcon::net::PairingExchange::Config config;
    config.code = s.code;
    config.identity = identity_;
    config.ttl_seconds = ttl_seconds_;
    config.now = now_;
    falcon::net::PairingError proto_err = falcon::net::PairingError::kOk;
    s.exchange = falcon::net::PairingExchange::responder(config, &proto_err);
    if (!s.exchange) {
        return error(-32603, std::string("Pairing protocol init failed: ")
                                 + falcon::net::pairing_error_message(proto_err));
    }
    board_.issue(s.code);  // 码窗准入（TTL / 计次与 NAS 本地流同源）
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
        json session{{"code", s->code},
                     {"expires_at", s->expires_at},
                     {"remaining_seconds", s->expires_at - now_()},
                     {"state", s->confirmed
                                   ? "confirmed"
                                   : (s->last_error.empty() ? "pending"
                                                            : "failed")}};
        if (!s->last_error.empty()) {
            session["error"] = s->last_error;
        }
        result["session"] = session;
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
    const PairedDevice& stored = upsert_device_locked(d);
    json device_json = device_to_json(stored);
    s->confirmed = true;
    save_locked();

    json result{{"paired", true}, {"device", device_json}};
    json devices = json::array();
    for (const auto& e : devices_) devices.push_back(device_to_json(e));
    result["devices"] = devices;
    return result;
}

const PairedDevice& PairingService::upsert_device_locked(const PairedDevice& d) {
    auto it = std::find_if(devices_.begin(), devices_.end(),
                           [&](const PairedDevice& e) { return e.id == d.id; });
    if (it != devices_.end()) {
        it->name = d.name;
        it->paired_at = d.paired_at;
        // 非空才覆盖：不带自报基址的重配对不清掉已知寻址
        if (!d.endpoint.empty()) it->endpoint = d.endpoint;
        return *it;
    }
    devices_.push_back(d);
    return devices_.back();
}

std::vector<PairedDevice> PairingService::devices() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return devices_;  // 台账快照：消费方（连接状态服务）自行增删
}

nlohmann::json PairingService::pair_exchange(const json& params) {
    const std::string frame_hex = param_string(params, 0);
    std::vector<uint8_t> frame;
    if (!hex_to_bytes(frame_hex, frame) || frame.empty()) {
        return error(-32602,
                     "Invalid params: need one hex-encoded pairing frame");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    Session* s = live_session_locked();
    if (!s || !s->exchange) {
        return error(-32000,
                     "No active pairing session; call falcon.pairStart first");
    }
    // 码窗准入先行（协议帧存在之前）：未签发/已消费/过期/锁定各回
    // 机器可读的清晰原因——错误码、过期码、重放码在这里就失败
    std::string normalized;
    const falcon::net::PairingError admit = board_.admit(s->code, normalized);
    if (admit != falcon::net::PairingError::kOk) {
        return error(-32000, std::string("One-time code rejected: ")
                                 + falcon::net::pairing_error_message(admit));
    }

    const std::vector<std::vector<uint8_t>> replies = s->exchange->feed(frame);
    json out_frames = json::array();
    for (const auto& f : replies) {
        out_frames.push_back(to_hex(f.data(), f.size()));
    }
    json result{{"frames", out_frames}};

    if (s->exchange->is_finished()) {
        const falcon::net::PairingResult r = s->exchange->poll();
        if (r.completed) {
            // 完成即消费（单次使用）：身份取验签通过的对端公钥，
            // 不信任任何调用方自报字段。params[1] 自报基址只作寻址
            // （UI-D2D-001 临时寻址；DDC-002b 设备通道落地后退役），
            // 不参与身份判定
            board_.consume(normalized);
            PairedDevice d;
            d.id = to_hex(r.peer_public_key.data(), r.peer_public_key.size());
            d.name = falcon::net::device_display_code(r.peer_public_key);
            d.paired_at = now_();
            d.endpoint = param_string(params, 1);
            const PairedDevice& stored = upsert_device_locked(d);
            s->confirmed = true;
            save_locked();
            result["state"] = "confirmed";
            result["device"] = device_to_json(stored);
        } else {
            board_.register_failure(normalized);  // 防在线猜测：计次锁定
            s->last_error = falcon::net::pairing_error_message(r.error);
            result["state"] = "failed";
            result["error"] = s->last_error;
        }
    } else {
        result["state"] = "pending";
    }
    return result;
}

void PairingService::set_pair_pump(PairPump pump) {
    std::lock_guard<std::mutex> lock(mutex_);
    pump_ = std::move(pump);
}

nlohmann::json PairingService::pair_enter(const json& params) {
    const std::string typed = param_string(params, 0);
    const std::string base_url = param_string(params, 1);
    if (typed.empty() || base_url.empty()) {
        return error(-32602,
                     "Invalid params: need pairing code and peer RPC base URL");
    }

    // 泵缝必须先接线；身份在本锁内解析（硬件派生/回落种子），拷出后
    // 交换全程不再碰成员——泵调用绝不持锁（对端应答可能回环到本服务）
    falcon::net::PairingIdentityKey identity;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!pump_) {
            return error(-32000, "Peer pump unavailable");
        }
        resolve_identity_locked();
        identity = identity_;
    }

    // SPAKE2 口令 = 对端签发的完整展示码形态（FLCN-XXXXX-XXXXX，
    // pairStart 的 s.code 原样）。手输容忍小写/漏杠/带前缀/空格：归一化
    // 后剥掉 FLCN 前缀（码字符表无 L，正文不可能撞前缀）再重排回展示
    // 形态——两侧口令逐字节一致才能确认通过
    std::string body = normalize_pairing_code(typed);
    if (body.rfind("FLCN", 0) == 0) body.erase(0, 4);
    if (body.empty()) {
        return error(-32602, "Invalid params: pairing code is empty");
    }
    if (body.size() != 10) {
        return error(-32602,
                     "Invalid params: pairing code must have 10 significant "
                     "characters");
    }
    const std::string code = "FLCN-" + body.substr(0, 5) + "-" + body.substr(5, 5);

    falcon::net::PairingExchange::Config config;
    config.code = code;
    config.identity = identity;
    config.ttl_seconds = 120;  // 与码窗同量级；看门狗在泵传输层
    falcon::net::PairingError err = falcon::net::PairingError::kOk;
    auto ex = falcon::net::PairingExchange::initiator(config, &err);
    if (!ex) {
        return error(-32000, std::string("Pairing handshake failed: ") +
                                 falcon::net::pairing_error_message(err));
    }

    // 泵循环：pending 非空即逐帧投对端 falcon.pairExchange，回帧逐枚
    // feed。正常 3 轮（pA / cA / identityA），上限 16 轮兜协议畸形
    std::vector<std::vector<uint8_t>> pending = ex->start();
    std::string pump_error;
    for (int round = 0; round < 16 && !pending.empty(); ++round) {
        std::vector<std::vector<uint8_t>> replies;
        bool peer_failed = false;
        for (const auto& frame : pending) {
            const json resp = pump_(base_url, to_hex(frame.data(), frame.size()));
            if (!resp.is_object()) {
                pump_error = "Malformed peer pump response";
                peer_failed = true;
                break;
            }
            if (resp.contains("error")) {
                // 两种形状：pairExchange 失败态的 error 为字符串；泵自身
                // 传输/业务失败（main 接线的 JsonRpcClient）为对象
                const json& e = resp["error"];
                if (e.is_string()) {
                    pump_error = e.get<std::string>();
                } else if (e.is_object() && e.contains("message")
                           && e["message"].is_string()) {
                    pump_error = e["message"].get<std::string>();
                } else {
                    pump_error = "peer rejected frame";
                }
                peer_failed = true;
                break;
            }
            for (const auto& h : resp.value("frames", json::array())) {
                if (!h.is_string()) continue;
                std::vector<uint8_t> bytes;
                if (hex_to_bytes(h.get<std::string>(), bytes) && !bytes.empty()) {
                    replies.push_back(std::move(bytes));
                }
            }
        }
        if (peer_failed) {
            return error(-32000, "Peer pairing failed: " + pump_error);
        }
        pending.clear();
        for (const auto& reply : replies) {
            auto out = ex->feed(reply);
            pending.insert(pending.end(), out.begin(), out.end());
        }
    }

    if (!ex->is_finished()) {
        return error(-32000, "Pairing stalled: peer exchange did not finish");
    }
    const falcon::net::PairingResult r = ex->poll();
    if (!r.completed) {
        return error(-32000, std::string("Pairing failed: ") +
                                 falcon::net::pairing_error_message(r.error));
    }

    // 本端入册对端身份（id = 验签通过的对端公钥 hex；对端在应答侧
    // pairExchange 完成时已注册本端公钥——双向台账各记对方）。
    // endpoint = 本端拨过的对端基址（params[1]，UI-D2D-001 临时寻址）
    PairedDevice d;
    d.id = to_hex(r.peer_public_key.data(), r.peer_public_key.size());
    d.name = falcon::net::device_display_code(r.peer_public_key);
    d.paired_at = now_();
    d.endpoint = base_url;
    const PairedDevice* stored = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stored = &upsert_device_locked(d);
        save_locked();
    }
    return json{{"state", "completed"}, {"device", device_to_json(*stored)}};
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
