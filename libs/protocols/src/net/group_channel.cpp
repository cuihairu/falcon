/**
 * @file group_channel.cpp
 * @brief 组同步真信道接线实现——线格式与生命周期约定见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/group_channel.hpp"

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

namespace falcon::net {
namespace {

/// 帧信封（版本字面量 GRP1 + 换行）
constexpr const char* kEnvelope = "GRP1\n";
constexpr std::size_t kEnvelopeSize = 5;
constexpr char kKindChange = '\x01';
constexpr char kKindSnapshot = '\x02';
constexpr char kKindRequest = '\x03';

/* ---- 长度前缀确定性序列化基元（与 change_identity 同风格） ---- */

void put_u8(std::string& out, std::uint8_t v)
{
    out.push_back(static_cast<char>(v));
}

void put_u32(std::string& out, std::uint32_t v)
{
    for (int shift = 24; shift >= 0; shift -= 8) {
        out.push_back(static_cast<char>((v >> shift) & 0xffu));
    }
}

void put_i64(std::string& out, std::int64_t v)
{
    std::uint64_t bits = 0;
    std::memcpy(&bits, &v, sizeof(bits));
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<char>((bits >> shift) & 0xffu));
    }
}

void put_lp(std::string& out, const std::string& s)
{
    put_u32(out, static_cast<std::uint32_t>(s.size()));
    out.append(s);
}

bool get_u8(const std::string& in, std::size_t& pos, std::uint8_t& v)
{
    if (pos + 1 > in.size()) {
        return false;
    }
    v = static_cast<std::uint8_t>(static_cast<unsigned char>(in[pos++]));
    return true;
}

bool get_u32(const std::string& in, std::size_t& pos, std::uint32_t& v)
{
    if (pos + 4 > in.size()) {
        return false;
    }
    v = 0;
    for (int i = 0; i < 4; ++i) {
        v = (v << 8)
            | static_cast<std::uint8_t>(static_cast<unsigned char>(in[pos++]));
    }
    return true;
}

bool get_i64(const std::string& in, std::size_t& pos, std::int64_t& v)
{
    if (pos + 8 > in.size()) {
        return false;
    }
    std::uint64_t bits = 0;
    for (int i = 0; i < 8; ++i) {
        bits = (bits << 8)
               | static_cast<std::uint8_t>(static_cast<unsigned char>(in[pos++]));
    }
    std::memcpy(&v, &bits, sizeof(v));
    return true;
}

bool get_lp(const std::string& in, std::size_t& pos, std::string& out)
{
    std::uint32_t len = 0;
    if (!get_u32(in, pos, len)) {
        return false;
    }
    if (pos + len > in.size()) {
        return false;
    }
    out.assign(in, pos, len);
    pos += len;
    return true;
}

bool envelope_matches(const std::string& frame, char kind)
{
    if (frame.size() < kEnvelopeSize + 1
            || frame.compare(0, kEnvelopeSize, kEnvelope) != 0) {
        return false;
    }
    return frame[kEnvelopeSize] == kind;
}

std::string make_frame(char kind, const std::string& payload)
{
    std::string frame;
    frame.reserve(kEnvelopeSize + 1 + payload.size());
    frame.append(kEnvelope);
    frame.push_back(kind);
    frame.append(payload);
    return frame;
}

std::string encode_member(const GroupMember& member)
{
    std::string out;
    put_lp(out, member.device_id);
    put_lp(out, member.name);
    put_i64(out, member.joined_at);
    put_lp(out, member.added_by);
    return out;
}

bool decode_member(const std::string& in, std::size_t& pos, GroupMember& m)
{
    return get_lp(in, pos, m.device_id) && get_lp(in, pos, m.name)
           && get_i64(in, pos, m.joined_at) && get_lp(in, pos, m.added_by);
}

} // namespace

std::string encode_group_change(const GroupChange& change)
{
    std::string payload;
    put_u8(payload, change.op == GroupChange::Op::kRemove ? 1u : 0u);
    put_lp(payload, change.group_id);
    put_i64(payload, change.version);
    payload.append(encode_member(change.member));
    put_lp(payload, change.actor_id);
    return make_frame(kKindChange, payload);
}

bool decode_group_change(const std::string& frame, GroupChange& out)
{
    if (!envelope_matches(frame, kKindChange)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    std::uint8_t op = 0;
    GroupChange change;
    if (!get_u8(payload, pos, op)) {
        return false;
    }
    if (op > 1u) {
        return false;
    }
    change.op = op == 1u ? GroupChange::Op::kRemove : GroupChange::Op::kAdd;
    if (!get_lp(payload, pos, change.group_id)
            || !get_i64(payload, pos, change.version)
            || !decode_member(payload, pos, change.member)
            || !get_lp(payload, pos, change.actor_id)) {
        return false;
    }
    if (pos != payload.size()) {  // 严格：尾随垃圾拒收
        return false;
    }
    out = std::move(change);
    return true;
}

std::string encode_group_snapshot(const DeviceGroupState& state)
{
    std::string payload;
    put_lp(payload, state.group_id);
    put_lp(payload, state.name);
    put_i64(payload, state.version);
    put_u32(payload, static_cast<std::uint32_t>(state.members.size()));
    for (const GroupMember& member : state.members) {
        payload.append(encode_member(member));
    }
    return make_frame(kKindSnapshot, payload);
}

bool decode_group_snapshot(const std::string& frame, DeviceGroupState& out)
{
    if (!envelope_matches(frame, kKindSnapshot)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    DeviceGroupState state;
    std::uint32_t count = 0;
    if (!get_lp(payload, pos, state.group_id)
            || !get_lp(payload, pos, state.name)
            || !get_i64(payload, pos, state.version)
            || !get_u32(payload, pos, count)) {
        return false;
    }
    // 数量与剩余字节数自洽性预检：每成员至少 16 字节（4 个长度前缀），
    // 挡住声明超大 count 的资源耗散帧
    if (count > (payload.size() - pos) / 16u) {
        return false;
    }
    state.members.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        GroupMember member;
        if (!decode_member(payload, pos, member)) {
            return false;
        }
        state.members.push_back(std::move(member));
    }
    if (pos != payload.size()) {
        return false;
    }
    out = std::move(state);
    return true;
}

std::string encode_snapshot_request(const std::string& group_id)
{
    std::string payload;
    put_lp(payload, group_id);
    return make_frame(kKindRequest, payload);
}

bool decode_snapshot_request(const std::string& frame, std::string& group_id)
{
    if (!envelope_matches(frame, kKindRequest)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    std::string id;
    if (!get_lp(payload, pos, id) || pos != payload.size()) {
        return false;
    }
    group_id = std::move(id);
    return true;
}

GroupFrameKind group_frame_kind(const std::string& frame)
{
    if (frame.size() < kEnvelopeSize + 1
            || frame.compare(0, kEnvelopeSize, kEnvelope) != 0) {
        return GroupFrameKind::kNone;
    }
    switch (frame[kEnvelopeSize]) {
    case kKindChange:
        return GroupFrameKind::kChange;
    case kKindSnapshot:
        return GroupFrameKind::kSnapshot;
    case kKindRequest:
        return GroupFrameKind::kSnapshotRequest;
    default:
        return GroupFrameKind::kNone;
    }
}

/* ---------------- GroupSyncMux ---------------- */

GroupSyncMux::~GroupSyncMux()
{
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    cv_.notify_all();
    for (std::unique_ptr<Pump>& pump : pumps_) {
        if (pump->thread.joinable()) {
            pump->thread.join();  // 有界：wait_message 硬顶即单轮上限
        }
    }
    pumps_.clear();
}

void GroupSyncMux::bind(GroupChangeBroadcaster& broadcaster,
                        GroupChangeApplier& applier)
{
    broadcaster_ = &broadcaster;
    applier_ = &applier;

    // 发送面：sink 按 peer_id 寻路（broadcaster 的 sink 是单槽，mux 是
    // 唯一注册方——多条通道共用一枚 mux）
    broadcaster.set_change_sink(
        [this](const std::string& peer_id, const GroupChange& change) {
            send_to_peer(peer_id, encode_group_change(change));
        });
    broadcaster.set_snapshot_sink(
        [this](const std::string& peer_id, const DeviceGroupState& snapshot) {
            send_to_peer(peer_id, encode_group_snapshot(snapshot));
        });
    // 补档请求：applier 缺口时向来源对端反查快照
    applier.set_snapshot_requester(
        [this](const std::string& from_peer, const std::string& group_id) {
            send_to_peer(from_peer, encode_snapshot_request(group_id));
        });
}

bool GroupSyncMux::attach(const std::string& peer_id,
                          DeviceChannelSession& channel)
{
    std::lock_guard<std::mutex> lock(mutex_);
    for (const std::unique_ptr<Pump>& pump : pumps_) {
        if (pump->peer_id == peer_id) {
            return false;  // 一对端一通道
        }
    }
    // 唯一_ptr 持有：pump 线程持 Pump*（指针稳定），后续 attach 再入
    // 不会失效既有 pump 的引用
    auto pump = std::make_unique<Pump>();
    pump->peer_id = peer_id;
    pump->channel = &channel;
    Pump* raw = pump.get();
    pump->thread = std::thread([this, raw] { pump_loop(*raw); });
    pumps_.push_back(std::move(pump));
    return true;
}

void GroupSyncMux::detach(const std::string& peer_id)
{
    Pump* victim = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const std::unique_ptr<Pump>& pump : pumps_) {
            if (pump->peer_id == peer_id && pump->thread.joinable()) {
                victim = pump.get();
                break;
            }
        }
    }
    if (!victim) {
        return;
    }
    // join 必须锁外：pump 退出路径要取锁（stop 检查/静默回看），持锁
    // join 与 pump 取锁互等
    cv_.notify_all();
    victim->thread.join();
    std::lock_guard<std::mutex> lock(mutex_);
    for (std::size_t i = 0; i < pumps_.size(); ++i) {
        if (pumps_[i].get() == victim) {
            pumps_.erase(pumps_.begin() + static_cast<long>(i));
            break;
        }
    }
}

std::vector<std::string> GroupSyncMux::attached_peers() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.reserve(pumps_.size());
    for (const std::unique_ptr<Pump>& pump : pumps_) {
        out.push_back(pump->peer_id);
    }
    return out;
}

void GroupSyncMux::pump_loop(Pump& pump)
{
    bool stopping = false;
    while (!stopping) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            stopping = stop_;
        }
        if (stopping) {
            break;
        }
        std::string frame;
        // 有界收帧（message_timeout_ms 硬顶）：静默即回看停机位
        if (!pump.channel->wait_message(frame)) {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait_for(lock, std::chrono::milliseconds(50),
                         [this] { return stop_; });
            continue;
        }
        handle_frame(pump, frame);
    }
}

void GroupSyncMux::handle_frame(const Pump& pump, const std::string& frame)
{
    if (!broadcaster_ || !applier_) {
        return;  // 未 bind 即有帧：装配错误，丢弃
    }
    switch (group_frame_kind(frame)) {
    case GroupFrameKind::kChange: {
        GroupChange change;
        if (decode_group_change(frame, change)) {
            applier_->receive(change, pump.peer_id);
        }
        break;
    }
    case GroupFrameKind::kSnapshot: {
        DeviceGroupState state;
        if (decode_group_snapshot(frame, state)) {
            applier_->receive_snapshot(state);
        }
        break;
    }
    case GroupFrameKind::kSnapshotRequest: {
        std::string group_id;
        if (decode_snapshot_request(frame, group_id)) {
            broadcaster_->send_snapshot(pump.peer_id, group_id);
        }
        break;
    }
    case GroupFrameKind::kNone:
    default:
        break;  // 非组同步帧 / 解不开：丢弃不入账
    }
}

void GroupSyncMux::send_to_peer(const std::string& peer_id,
                                const std::string& frame)
{
    DeviceChannelSession* channel = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const std::unique_ptr<Pump>& pump : pumps_) {
            if (pump->peer_id == peer_id && pump->channel != nullptr) {
                channel = pump->channel;
                break;
            }
        }
    }
    if (channel) {
        channel->send(frame);  // 锁外发送；失败=未达（上层连接面重试）
    }
}

} // namespace falcon::net
