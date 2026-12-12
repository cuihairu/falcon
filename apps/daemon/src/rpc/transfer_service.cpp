/**
 * @file transfer_service.cpp
 * @brief daemon 设备传送服务实现（todo DDC-005b）——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-04
 */

#include "rpc/transfer_service.hpp"

#include <falcon/protocols/file_hash.hpp>
#include <falcon/protocols/fs_rename.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <sstream>

namespace falcon::daemon::rpc {
namespace {

using json = nlohmann::json;

// 帧类型（design/device-transfer.md §4）
constexpr std::uint8_t kFrameOffer = 0x01;
constexpr std::uint8_t kFrameAccept = 0x02;
constexpr std::uint8_t kFrameRefuse = 0x03;
constexpr std::uint8_t kFrameChunk = 0x04;
constexpr std::uint8_t kFrameAck = 0x05;
constexpr std::uint8_t kFrameDone = 0x06;
constexpr std::uint8_t kFrameResult = 0x07;

json error(int code, const std::string& message) {
    return json{{"error", json{{"code", code}, {"message", message}}}};
}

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

std::string to_hex(const std::uint8_t* data, std::size_t len) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 0x0f]);
    }
    return out;
}

/// 接收侧文件名净化（设计 §5）：拒绝路径分隔、..、前导点、空名
bool receiver_name_ok(const std::string& name) {
    if (name.empty() || name.size() > 255) return false;
    if (name.front() == '.') return false;
    if (name.find('/') != std::string::npos) return false;
    if (name.find('\\') != std::string::npos) return false;
    if (name == "..") return false;
    if (name.find("..") != std::string::npos) return false;
    return true;
}

json record_to_json(const TransferRecord& r) {
    return json{{"id", r.id},
                {"device_id", r.device_id},
                {"direction", r.direction},
                {"name", r.name},
                {"path", r.local_path},
                {"size", r.size},
                {"sha256", r.sha256},
                {"status", r.status},
                {"transferred", r.transferred},
                {"created_at", r.created_at},
                {"updated_at", r.updated_at},
                {"reason", r.reason}};
}

} // namespace

void wire_loopback_transport(TransferTransport& a, TransferTransport& b) {
    // a 发出的帧到达 b 的入站钩子（deliver 由各端绑自己的 enqueue_inbound）
    a.send = [&b](const std::vector<std::uint8_t>& f) { b.deliver(f); };
    b.send = [&a](const std::vector<std::uint8_t>& f) { a.deliver(f); };
}

std::vector<std::uint8_t> make_transfer_frame(std::uint8_t type,
                                              const json& body,
                                              const std::vector<std::uint8_t>& payload) {
    const std::string body_text = body.dump();
    const std::uint32_t total =
        static_cast<std::uint32_t>(1 + body_text.size() + payload.size());
    std::vector<std::uint8_t> out;
    out.reserve(4 + total);
    out.push_back(static_cast<std::uint8_t>(total >> 24));
    out.push_back(static_cast<std::uint8_t>(total >> 16));
    out.push_back(static_cast<std::uint8_t>(total >> 8));
    out.push_back(static_cast<std::uint8_t>(total));
    out.push_back(type);
    out.insert(out.end(), body_text.begin(), body_text.end());
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

bool parse_transfer_frame(const std::vector<std::uint8_t>& frame,
                          std::uint8_t& type, json& body,
                          std::vector<std::uint8_t>& payload) {
    if (frame.size() < 5) return false;
    const std::uint32_t total = (static_cast<std::uint32_t>(frame[0]) << 24) |
                                (static_cast<std::uint32_t>(frame[1]) << 16) |
                                (static_cast<std::uint32_t>(frame[2]) << 8) |
                                static_cast<std::uint32_t>(frame[3]);
    if (total < 1 || frame.size() - 4 < total) return false;
    type = frame[4];
    // CHUNK 等帧在 JSON 后跟裸载荷：取首个 '{' 到配对 '}' 为 JSON 头
    // （字符串感知大括号扫描，desktop file_transfer.cpp 同法），其余为
    // 载荷。nlohmann 严格解析不容忍尾部字节，不能按 total-1 整段喂。
    std::size_t json_end = 0;
    bool has_body = false;
    int depth = 0;
    bool in_str = false;
    for (std::size_t i = 5; i < frame.size(); ++i) {
        const char c = static_cast<char>(frame[i]);
        if (in_str) {
            if (c == '\\' && i + 1 < frame.size()) {
                ++i;
            } else if (c == '"') {
                in_str = false;
            }
            continue;
        }
        if (c == '"') {
            in_str = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0) {
                json_end = i;
                has_body = true;
                break;
            }
        }
    }
    try {
        body = json::parse(frame.begin() + 5, frame.begin() + json_end + 1);
    } catch (const json::exception& e) {
        return false;
    }
    payload.assign(frame.begin() + json_end + 1, frame.end());
    return true;
}

// ============================================================================
// 引擎进行态（worker 独占）
// ============================================================================

struct TransferService::Engine {
    /// 停等发送侧：wait_accept → sending（CHUNK/ACK 循环）→ wait_result
    struct Send {
        std::string id;
        std::string path;
        std::uint64_t size = 0;
        std::string sha256;
        std::uint64_t offset = 0;   ///< 已确认偏移（最近 ACK / resume 基点）
        std::int64_t deadline = 0;  ///< 等帧截止（epoch 秒）
        std::ifstream in;           ///< 源文件读句柄（每传送独立）
    };

    /// 接收侧：.part 增量落盘，DONE 终验后原子改名
    struct Recv {
        std::string id;
        std::string name;
        std::string sha256;
        std::uint64_t size = 0;
        std::uint64_t received = 0;
        std::string part_path;
        std::string final_path;
        std::ofstream part;
    };

    std::map<std::string, Send> sends;
    std::map<std::string, Recv> recvs;
};

TransferService::TransferService() : TransferService(Config{}) {}

TransferService::TransferService(Config config) : config_(std::move(config)) {
    if (!config_.now) {
        config_.now = [] {
            return std::chrono::duration_cast<std::chrono::seconds>(
                       std::chrono::system_clock::now().time_since_epoch())
                .count();
        };
    }
    if (config_.chunk_size == 0) config_.chunk_size = 262144;
    if (config_.max_file_size == 0) config_.max_file_size = 2ull << 30;
    engine_ = std::make_unique<Engine>();
    worker_ = std::thread([this] { run_worker(); });
}

TransferService::~TransferService() {
    stop_ = true;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        queue_cv_.notify_all();
    }
    if (worker_.joinable()) worker_.join();
}

void TransferService::bind_transport(TransferTransport* transport) {
    transport_ = transport;
}

void TransferService::set_submit_observer(
    std::function<void(const std::string&, const std::string&)> observer) {
    submit_observer_ = std::move(observer);
}

void TransferService::set_inbound_authorizer(
    std::function<bool(const std::string& peer_id)> auth) {
    std::lock_guard<std::mutex> lock(authorizer_mutex_);
    inbound_authorizer_ = std::move(auth);
}

std::int64_t TransferService::clock_now() const { return config_.now(); }

void TransferService::update_record(
    const std::string& id, const std::function<void(TransferRecord&)>& mutate) {
    std::lock_guard<std::mutex> lock(records_mutex_);
    auto it = records_.find(id);
    if (it == records_.end()) return;
    mutate(it->second);
    it->second.updated_at = clock_now();
}

void TransferService::enqueue_inbound(
    const std::vector<std::uint8_t>& frame) {
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        inbound_.push_back(frame);
    }
    queue_cv_.notify_all();
}

// ============================================================================
// RPC 面
// ============================================================================

nlohmann::json TransferService::submit_transfer(const json& params) {
    const std::string device = param_string(params, 0);
    const std::string path = param_string(params, 1);
    if (device.empty() || path.empty()) {
        return error(-32602,
                     "Invalid params: need device id and local file path");
    }
    if (!transport_ || !transport_->send) {
        return error(-32000,
                     "Transfer transport not bound; device channel required");
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(
            std::filesystem::path(path), ec)) {
        return error(-32000, "Not a regular file: " + path);
    }

    // id 预生成（设计 §4d：台账先于引擎事件存在）
    std::random_device rd;
    std::array<std::uint8_t, 8> raw{};
    for (auto& b : raw) b = static_cast<std::uint8_t>(rd() & 0xff);
    const std::string id = "xfer-" + to_hex(raw.data(), raw.size());

    const std::string name =
        std::filesystem::path(path).filename().generic_string();
    if (name.empty()) {
        return error(-32000, "Path has no file name: " + path);
    }

    TransferRecord record;
    record.id = id;
    record.device_id = device;
    record.direction = "send";
    record.name = name;
    record.local_path = path;
    record.status = "queued";
    record.created_at = clock_now();
    record.updated_at = record.created_at;
    {
        std::lock_guard<std::mutex> lock(records_mutex_);
        records_[id] = record;
    }

    // 路由登记（UI-D2D-001）：send 缝不带设备上下文，帧泵靠本回调把
    // transfer id 绑到对端设备；RPC 线程回调，observer 不得阻塞
    if (submit_observer_) {
        submit_observer_(id, device);
    }

    Control c;
    c.kind = Control::Kind::kStartSend;
    c.id = id;
    c.device_id = device;
    c.path = path;
    c.name = name;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        controls_.push_back(std::move(c));
    }
    queue_cv_.notify_all();
    return record_to_json(record);
}

nlohmann::json TransferService::transfer_status(const json& params) {
    const std::string filter = param_string(params, 0);
    std::vector<TransferRecord> rows;
    {
        std::lock_guard<std::mutex> lock(records_mutex_);
        for (const auto& [id, r] : records_) {
            if (!filter.empty() && id != filter) continue;
            rows.push_back(r);
        }
    }
    if (!filter.empty() && rows.empty()) {
        return error(-32000, "Unknown transfer: " + filter);
    }
    json summary{{"active", 0}, {"done", 0}, {"failed", 0}};
    json out = json::array();
    for (const auto& r : rows) {
        out.push_back(record_to_json(r));
        const bool active = r.status == "queued" || r.status == "sending";
        if (active) {
            summary["active"] = summary["active"].get<int>() + 1;
        } else if (r.status == "done") {
            summary["done"] = summary["done"].get<int>() + 1;
        } else if (r.status == "failed" || r.status == "refused" ||
                   r.status == "canceled") {
            summary["failed"] = summary["failed"].get<int>() + 1;
        }
    }
    return json{{"transfers", out}, {"summary", summary}};
}

nlohmann::json TransferService::cancel_transfer(const json& params) {
    const std::string id = param_string(params, 0);
    if (id.empty()) {
        return error(-32602, "Invalid params: need transfer id");
    }
    {
        std::lock_guard<std::mutex> lock(records_mutex_);
        const auto it = records_.find(id);
        if (it == records_.end()) {
            return error(-32000, "Unknown transfer: " + id);
        }
        if (it->second.status != "queued" && it->second.status != "sending") {
            return error(-32000, "Transfer not cancellable in state: " +
                                     it->second.status);
        }
    }
    Control c;
    c.kind = Control::Kind::kCancel;
    c.id = id;
    {
        std::lock_guard<std::mutex> lock(queue_mutex_);
        controls_.push_back(std::move(c));
    }
    queue_cv_.notify_all();
    // 取消由 worker 落账（终态写单一事实源）；此处回当前行
    std::lock_guard<std::mutex> lock(records_mutex_);
    return record_to_json(records_[id]);
}

std::vector<TransferRecord> TransferService::records_snapshot() const {
    std::lock_guard<std::mutex> lock(records_mutex_);
    std::vector<TransferRecord> out;
    out.reserve(records_.size());
    for (const auto& [id, r] : records_) out.push_back(r);
    return out;
}

bool TransferService::record_snapshot(const std::string& id,
                                      TransferRecord& out) const {
    std::lock_guard<std::mutex> lock(records_mutex_);
    const auto it = records_.find(id);
    if (it == records_.end()) return false;
    out = it->second;
    return true;
}

// ============================================================================
// worker：控制面 + 帧状态机（全部引擎状态在本线程触碰）
// ============================================================================

void TransferService::run_worker() {
    while (!stop_) {
        std::deque<std::vector<std::uint8_t>> frames;
        std::deque<Control> ctrls;
        bool has_activity = false;
        {
            std::unique_lock<std::mutex> lock(queue_mutex_);
            // 有进行中传送时空转 250ms 限（看门狗/取消低延迟）；否则挂起
            has_activity = !engine_->sends.empty() || !engine_->recvs.empty();
            if (inbound_.empty() && controls_.empty()) {
                queue_cv_.wait_for(lock, has_activity ? std::chrono::milliseconds(250)
                                                      : std::chrono::seconds(5));
            }
            frames.swap(inbound_);
            ctrls.swap(controls_);
        }
        for (auto& c : ctrls) handle_control(c);
        for (auto& f : frames) handle_frame(f);

        // 看门狗：等帧超时的发送侧 → failed（惰性检查）
        const std::int64_t now = clock_now();
        std::vector<std::string> expired;
        for (const auto& [id, s] : engine_->sends) {
            if (s.deadline > 0 && now > s.deadline) expired.push_back(id);
        }
        for (const auto& id : expired) {
            engine_->sends.erase(id);
            update_record(id, [](TransferRecord& r) {
                r.status = "failed";
                r.reason = "timeout";
            });
        }
    }
}

void TransferService::handle_control(const Control& c) {
    if (c.kind == Control::Kind::kCancel) {
        // 发送侧：摘状态机停发；接收侧：删 .part + 回 RESULT(canceled)
        if (engine_->sends.erase(c.id) > 0) {
            update_record(c.id, [](TransferRecord& r) {
                r.status = "canceled";
                r.reason = "canceled by user";
            });
            return;
        }
        const auto rit = engine_->recvs.find(c.id);
        if (rit != engine_->recvs.end()) {
            if (rit->second.part.is_open()) rit->second.part.close();
            std::error_code ec;
            std::filesystem::remove(rit->second.part_path, ec);
            engine_->recvs.erase(rit);
            if (transport_ && transport_->send) {
                transport_->send(make_transfer_frame(
                    kFrameResult,
                    json{{"id", c.id}, {"ok", false}, {"reason", "canceled"}}));
            }
            update_record(c.id, [](TransferRecord& r) {
                r.status = "canceled";
                r.reason = "canceled by user";
            });
        }
        return;
    }

    // kStartSend：worker 上算哈希（流式，不占 RPC 线程），成功即发 OFFER
    const std::string sha = falcon::FileHasher::calculate_streaming(
        c.path, falcon::HashAlgorithm::SHA256);
    if (sha.empty()) {
        update_record(c.id, [](TransferRecord& r) {
            r.status = "failed";
            r.reason = "hash failed";
        });
        return;
    }
    std::error_code ec;
    const std::uint64_t size =
        static_cast<std::uint64_t>(std::filesystem::file_size(c.path, ec));
    if (ec) {
        update_record(c.id, [](TransferRecord& r) {
            r.status = "failed";
            r.reason = "stat failed";
        });
        return;
    }
    if (size > config_.max_file_size) {
        update_record(c.id, [&](TransferRecord& r) {
            r.status = "failed";
            r.reason = "size";
        });
        return;
    }

    Engine::Send s;
    s.id = c.id;
    s.path = c.path;
    s.size = size;
    s.sha256 = sha;
    s.offset = 0;
    s.deadline = clock_now() + config_.watchdog_seconds;
    engine_->sends[c.id] = std::move(s);
    update_record(c.id, [&](TransferRecord& r) {
        r.size = size;
        r.sha256 = sha;
        r.status = "sending";
    });
    engine_->sends[c.id].in.open(c.path, std::ios::binary);
    if (!engine_->sends[c.id].in) {
        engine_->sends.erase(c.id);
        update_record(c.id, [](TransferRecord& r) {
            r.status = "failed";
            r.reason = "open failed";
        });
        return;
    }
    transport_->send(make_transfer_frame(
        kFrameOffer, json{{"id", c.id},
                          {"from", c.device_id},
                          {"name", c.name},
                          {"size", size},
                          {"sha256", sha},
                          {"chunk", config_.chunk_size}}));
}

void TransferService::handle_frame(const std::vector<std::uint8_t>& frame) {
    std::uint8_t type = 0;
    json body;
    std::vector<std::uint8_t> payload;
    if (!parse_transfer_frame(frame, type, body, payload)) return;

    switch (type) {
    case kFrameOffer: handle_offer(body); break;
    case kFrameAccept: handle_accept(body); break;
    case kFrameRefuse: handle_refuse(body); break;
    case kFrameChunk: handle_chunk(body, payload); break;
    case kFrameAck: handle_ack(body); break;
    case kFrameDone: handle_done(body); break;
    case kFrameResult: handle_result(body); break;
    default: break;  // 未知类型忽略（向前兼容）
    }
}

void TransferService::handle_offer(const json& body) {
    const std::string id = body.value("id", "");
    const std::string from = body.value("from", "");
    // DDC-008a 入站授权门：先于一切校验/落账/落盘；默认拒绝语义在
    // DevicePermissionStore::check（未注入/无效 id 一律 false）。锁内只
    // 取副本再调用，防回调重入本类时死锁
    std::function<bool(const std::string&)> auth;
    {
        std::lock_guard<std::mutex> lock(authorizer_mutex_);
        auth = inbound_authorizer_;
    }
    if (auth && !auth(from)) {
        transport_->send(make_transfer_frame(
            kFrameRefuse, json{{"id", id}, {"reason", "unauthorized"}}));
        return;
    }
    const std::string name = body.value("name", "");
    const std::uint64_t size = body.value("size", std::uint64_t{0});
    const std::string sha = body.value("sha256", "");
    const std::uint64_t chunk = body.value("chunk", config_.chunk_size);
    const std::string refuse = [&](void) -> std::string {
        if (!config_.auto_accept) return "refused";
        if (!receiver_name_ok(name)) return "name";
        if (size > config_.max_file_size) return "size";
        if (sha.size() != 64) return "digest";
        if (chunk == 0 || chunk > (64ull << 20)) return "chunk";
        namespace fs = std::filesystem;
        if (!config_.save_dir.empty()) {
            std::error_code ec;
            fs::create_directories(config_.save_dir, ec);
            if (fs::exists(fs::path(config_.save_dir) / name, ec)) {
                return "exists";
            }
        }
        return {};
    }();
    if (!refuse.empty()) {
        transport_->send(make_transfer_frame(
            kFrameRefuse, json{{"id", id}, {"reason", refuse}}));
        return;
    }

    Engine::Recv r;
    r.id = id;
    r.name = name;
    r.sha256 = sha;
    r.size = size;
    namespace fs = std::filesystem;
    const fs::path dir = config_.save_dir.empty() ? fs::current_path()
                                                  : fs::path(config_.save_dir);
    r.part_path = (dir / (name + ".part")).generic_string();
    r.final_path = (dir / name).generic_string();
    r.part.open(r.part_path, std::ios::binary | std::ios::trunc);
    if (!r.part) {
        transport_->send(make_transfer_frame(
            kFrameRefuse, json{{"id", id}, {"reason", "io"}}));
        return;
    }
    engine_->recvs[id] = std::move(r);

    // 台账：接收行与发送行同一形状（界面同一数据源）
    TransferRecord record;
    record.id = id;
    // DDC-008a 起 OFFER 携带发送方自报 id（from）；通道级强身份随 DDC-002b
    // 接管后可改为不可伪造的来源
    record.device_id = from;
    record.direction = "receive";
    record.name = name;
    record.local_path = r.final_path;
    record.size = size;
    record.sha256 = sha;
    record.status = "sending";
    record.created_at = clock_now();
    record.updated_at = record.created_at;
    {
        std::lock_guard<std::mutex> lock(records_mutex_);
        records_[id] = record;
    }
    transport_->send(make_transfer_frame(
        kFrameAccept, json{{"id", id}, {"offset", 0}}));
}

void TransferService::handle_accept(const json& body) {
    const std::string id = body.value("id", "");
    const auto it = engine_->sends.find(id);
    if (it == engine_->sends.end()) return;
    it->second.offset = body.value("offset", std::uint64_t{0});
    it->second.in.clear();
    it->second.in.seekg(static_cast<std::streamoff>(it->second.offset));
    send_next_chunk(id);
}

void TransferService::send_next_chunk(const std::string& id) {
    const auto it = engine_->sends.find(id);
    if (it == engine_->sends.end()) return;
    Engine::Send& s = it->second;
    if (s.offset >= s.size) {
        // 全部确认：收尾帧（RESULT 回来后终态）
        transport_->send(make_transfer_frame(kFrameDone, json{{"id", id}}));
        s.deadline = clock_now() + config_.watchdog_seconds;
        return;
    }
    const std::uint64_t len =
        std::min<std::uint64_t>(config_.chunk_size, s.size - s.offset);
    std::vector<char> buf(static_cast<std::size_t>(len));
    s.in.read(buf.data(), static_cast<std::streamsize>(len));
    if (s.in.gcount() != static_cast<std::streamsize>(len)) {
        engine_->sends.erase(it);
        update_record(id, [](TransferRecord& r) {
            r.status = "failed";
            r.reason = "read failed";
        });
        return;
    }
    std::vector<std::uint8_t> payload(buf.begin(), buf.end());
    transport_->send(make_transfer_frame(
        kFrameChunk,
        json{{"id", id}, {"seq", s.offset / config_.chunk_size},
             {"offset", s.offset}, {"size", len}},
        payload));
    s.deadline = clock_now() + config_.watchdog_seconds;
}

void TransferService::handle_refuse(const json& body) {
    const std::string id = body.value("id", "");
    if (engine_->sends.erase(id) == 0) return;
    const std::string reason = body.value("reason", "refused");
    update_record(id, [&](TransferRecord& r) {
        r.status = "refused";
        r.reason = reason;
    });
}

void TransferService::handle_ack(const json& body) {
    const std::string id = body.value("id", "");
    const auto it = engine_->sends.find(id);
    if (it == engine_->sends.end()) return;
    const std::uint64_t offset = body.value("offset", std::uint64_t{0});
    if (offset > it->second.size) return;  // 越界 ACK 忽略
    it->second.offset = offset;
    update_record(id, [&](TransferRecord& r) { r.transferred = offset; });
    send_next_chunk(id);
}

void TransferService::handle_chunk(const json& body,
                                   const std::vector<std::uint8_t>& payload) {
    const std::string id = body.value("id", "");
    const auto it = engine_->recvs.find(id);
    if (it == engine_->recvs.end()) return;
    Engine::Recv& r = it->second;
    const std::uint64_t offset = body.value("offset", std::uint64_t{0});
    const std::uint64_t size = body.value("size", std::uint64_t{0});
    if (payload.size() != size || size == 0 ||
        size > config_.chunk_size || offset != r.received) {
        // 坏数据即断（设计 §4b：坏数据失败删 .part，不保留续传基点）
        r.part.close();
        std::error_code ec;
        std::filesystem::remove(r.part_path, ec);
        engine_->recvs.erase(it);
        transport_->send(make_transfer_frame(
            kFrameResult,
            json{{"id", id}, {"ok", false}, {"reason", "sequence"}}));
        update_record(id, [](TransferRecord& r) {
            r.status = "failed";
            r.reason = "sequence";
        });
        return;
    }
    r.part.write(reinterpret_cast<const char*>(payload.data()),
                 static_cast<std::streamsize>(payload.size()));
    if (!r.part) {
        r.part.close();
        std::error_code ec;
        std::filesystem::remove(r.part_path, ec);
        engine_->recvs.erase(it);
        transport_->send(make_transfer_frame(
            kFrameResult, json{{"id", id}, {"ok", false}, {"reason", "io"}}));
        update_record(id, [](TransferRecord& r) {
            r.status = "failed";
            r.reason = "io";
        });
        return;
    }
    r.received += size;
    update_record(id, [&](TransferRecord& rec) { rec.transferred = r.received; });
    transport_->send(make_transfer_frame(
        kFrameAck, json{{"id", id},
                        {"seq", body.value("seq", std::uint64_t{0})},
                        {"offset", r.received}}));
}

void TransferService::handle_done(const json& body) {
    const std::string id = body.value("id", "");
    const auto it = engine_->recvs.find(id);
    if (it == engine_->recvs.end()) return;
    Engine::Recv& r = it->second;
    r.part.close();

    auto fail = [&](const char* reason) {
        std::error_code ec;
        std::filesystem::remove(r.part_path, ec);
        engine_->recvs.erase(it);
        transport_->send(make_transfer_frame(
            kFrameResult, json{{"id", id}, {"ok", false}, {"reason", reason}}));
        update_record(id, [&](TransferRecord& rec) {
            rec.status = "failed";
            rec.reason = reason;
        });
    };

    if (r.received != r.size) {
        fail("incomplete");
        return;
    }
    const std::string sha =
        falcon::FileHasher::calculate_streaming(r.part_path,
                                                falcon::HashAlgorithm::SHA256);
    if (sha != r.sha256) {
        fail("digest");
        return;
    }
    // 校验通过才落最终名（原子改名；Windows sharing violation 是 transient，
    // 走协议库重试 helper）
    const falcon::protocols::detail::RenameRetryResult renamed =
        falcon::protocols::detail::rename_with_retry(
            std::filesystem::path(r.part_path),
            std::filesystem::path(r.final_path));
    if (!renamed.ok) {
        fail("io");
        return;
    }
    // Both values must be captured before the entry is erased below: the
    // success-path ledger lambda runs after the erase, where `r` (a
    // reference into the map value) dangles — reading `r.size` there yields
    // whatever the freed slot holds, so the receive row reported garbage
    // "transferred" bytes.
    const std::uint64_t final_size = r.size;
    engine_->recvs.erase(it);
    transport_->send(make_transfer_frame(
        kFrameResult, json{{"id", id}, {"ok", true}}));
    update_record(id, [&](TransferRecord& rec) {
        rec.status = "done";
        rec.transferred = final_size;
    });
}

void TransferService::handle_result(const json& body) {
    const std::string id = body.value("id", "");
    if (engine_->sends.erase(id) == 0) return;
    const bool ok = body.value("ok", false);
    update_record(id, [&](TransferRecord& r) {
        if (ok) {
            r.status = "done";
            r.transferred = r.size;
        } else {
            r.status = "failed";
            r.reason = body.value("reason", "failed");
        }
    });
}

} // namespace falcon::daemon::rpc
