/**
 * @file group_channel.cpp
 * @brief 组与授权同步真信道接线实现——线格式与生命周期约定见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-06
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
constexpr char kKindPermChange = '\x04';
constexpr char kKindPermSnapshot = '\x05';
constexpr char kKindPermRequest = '\x06';
constexpr char kKindInviteJoinRequest = '\x07';
constexpr char kKindInviteJoinAck = '\x08';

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

/* ---- 授权同步帧（kind 0x04..0x06；同基元同严格解码） ---- */

/// 一条活授权的最小编码字节数（3 个长度前缀 + 能力 1 + 时刻 8）：
/// 快照 count 与剩余字节数自洽性预检用（挡超大 count 资源耗散帧）
constexpr std::size_t kMinGrantBytes = 3 * 4 + 1 + 8;

bool capability_in_range(std::uint8_t v)
{
    return v <= static_cast<std::uint8_t>(DeviceCapability::kStorageBrowse);
}

std::string encode_grant(const DeviceGrant& grant)
{
    std::string out;
    put_lp(out, grant.peer_id);
    put_u8(out, static_cast<std::uint8_t>(grant.capability));
    put_i64(out, grant.granted_at);
    put_lp(out, grant.granted_by);
    return out;
}

bool decode_grant(const std::string& in, std::size_t& pos, DeviceGrant& g)
{
    std::uint8_t capability = 0;
    if (!get_lp(in, pos, g.peer_id) || !get_u8(in, pos, capability)
            || capability_in_range(capability) == false
            || !get_i64(in, pos, g.granted_at)
            || !get_lp(in, pos, g.granted_by)) {
        return false;
    }
    g.capability = static_cast<DeviceCapability>(capability);
    return true;
}

std::string encode_permission_change(const PermissionChange& change)
{
    std::string payload;
    put_u8(payload, change.op == PermissionChange::Op::kRevoke ? 1u : 0u);
    put_lp(payload, change.peer_id);
    put_u8(payload, static_cast<std::uint8_t>(change.capability));
    put_i64(payload, change.version);
    put_lp(payload, change.actor_id);
    put_i64(payload, change.at);
    return make_frame(kKindPermChange, payload);
}

bool decode_permission_change(const std::string& frame, PermissionChange& out)
{
    if (!envelope_matches(frame, kKindPermChange)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    std::uint8_t op = 0;
    std::uint8_t capability = 0;
    PermissionChange change;
    if (!get_u8(payload, pos, op) || op > 1u) {
        return false;
    }
    change.op = op == 1u ? PermissionChange::Op::kRevoke
                         : PermissionChange::Op::kGrant;
    if (!get_lp(payload, pos, change.peer_id)
            || !get_u8(payload, pos, capability)
            || capability_in_range(capability) == false
            || !get_i64(payload, pos, change.version)
            || !get_lp(payload, pos, change.actor_id)
            || !get_i64(payload, pos, change.at)) {
        return false;
    }
    if (pos != payload.size()) {  // 严格：尾随垃圾拒收
        return false;
    }
    change.capability = static_cast<DeviceCapability>(capability);
    out = std::move(change);
    return true;
}

std::string encode_permission_snapshot(
    const DevicePermissionStore::Snapshot& state)
{
    std::string payload;
    put_i64(payload, state.version);
    put_u32(payload, static_cast<std::uint32_t>(state.grants.size()));
    for (const DeviceGrant& grant : state.grants) {
        payload.append(encode_grant(grant));
    }
    return make_frame(kKindPermSnapshot, payload);
}

bool decode_permission_snapshot(const std::string& frame,
                                DevicePermissionStore::Snapshot& out)
{
    if (!envelope_matches(frame, kKindPermSnapshot)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    DevicePermissionStore::Snapshot state;
    std::uint32_t count = 0;
    if (!get_i64(payload, pos, state.version)
            || !get_u32(payload, pos, count)) {
        return false;
    }
    // 数量与剩余字节数自洽性预检（同组快照姿态）
    if (count > (payload.size() - pos) / kMinGrantBytes) {
        return false;
    }
    state.grants.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        DeviceGrant grant;
        if (!decode_grant(payload, pos, grant)) {
            return false;
        }
        state.grants.push_back(std::move(grant));
    }
    if (pos != payload.size()) {
        return false;
    }
    out = std::move(state);
    return true;
}

std::string encode_permission_snapshot_request()
{
    return make_frame(kKindPermRequest, {});
}

bool decode_permission_snapshot_request(const std::string& frame)
{
    if (!envelope_matches(frame, kKindPermRequest)) {
        return false;
    }
    return frame.size() == kEnvelopeSize + 1;  // 无载荷，多一字节即拒
}

/* ---- 邀请入组握手帧（kind 0x07/0x08；同基元同严格解码） ---- */

std::string encode_invite_join_request(const InviteJoinRequest& request)
{
    std::string payload;
    put_lp(payload, request.invite.invite.group_id);
    put_lp(payload, request.invite.invite.code);
    put_lp(payload, request.invite.invite.issued_by);
    put_i64(payload, request.invite.invite.created_at);
    put_i64(payload, request.invite.invite.expires_at);
    put_lp(payload, request.invite.issuer_public_key);
    put_lp(payload, request.invite.signature);
    put_lp(payload, request.joining_device_id);
    put_lp(payload, request.joining_name);
    put_lp(payload,
          std::string(reinterpret_cast<const char*>(request.proof.data()),
                      request.proof.size()));
    return make_frame(kKindInviteJoinRequest, payload);
}

bool decode_invite_join_request(const std::string& frame,
                                InviteJoinRequest& out)
{
    if (!envelope_matches(frame, kKindInviteJoinRequest)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    InviteJoinRequest request;
    std::string proof;
    if (!get_lp(payload, pos, request.invite.invite.group_id)
            || !get_lp(payload, pos, request.invite.invite.code)
            || !get_lp(payload, pos, request.invite.invite.issued_by)
            || !get_i64(payload, pos, request.invite.invite.created_at)
            || !get_i64(payload, pos, request.invite.invite.expires_at)
            || !get_lp(payload, pos, request.invite.issuer_public_key)
            || !get_lp(payload, pos, request.invite.signature)
            || !get_lp(payload, pos, request.joining_device_id)
            || !get_lp(payload, pos, request.joining_name)
            || !get_lp(payload, pos, proof)
            || proof.size() != request.proof.size()) {
        return false;
    }
    std::memcpy(request.proof.data(), proof.data(), proof.size());
    if (pos != payload.size()) {  // 严格：尾随垃圾拒收
        return false;
    }
    out = std::move(request);
    return true;
}

std::string encode_invite_join_ack(const InviteJoinAck& ack)
{
    std::string payload;
    put_u8(payload,
           static_cast<std::uint8_t>(static_cast<unsigned>(ack.error)));
    put_lp(payload, ack.group_id);
    put_i64(payload, ack.version);
    return make_frame(kKindInviteJoinAck, payload);
}

bool decode_invite_join_ack(const std::string& frame, InviteJoinAck& out)
{
    if (!envelope_matches(frame, kKindInviteJoinAck)) {
        return false;
    }
    const std::string payload = frame.substr(kEnvelopeSize + 1);
    std::size_t pos = 0;
    std::uint8_t error = 0;
    InviteJoinAck ack;
    // 错误码合法域钉在枚举末端（越界编码一律拒收）
    if (!get_u8(payload, pos, error)
            || error > static_cast<std::uint8_t>(InviteJoinError::kUsed)
            || !get_lp(payload, pos, ack.group_id)
            || !get_i64(payload, pos, ack.version)) {
        return false;
    }
    if (pos != payload.size()) {
        return false;
    }
    ack.error = static_cast<InviteJoinError>(error);
    out = std::move(ack);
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
    case kKindPermChange:
        return GroupFrameKind::kPermChange;
    case kKindPermSnapshot:
        return GroupFrameKind::kPermSnapshot;
    case kKindPermRequest:
        return GroupFrameKind::kPermSnapshotRequest;
    case kKindInviteJoinRequest:
        return GroupFrameKind::kInviteJoinRequest;
    case kKindInviteJoinAck:
        return GroupFrameKind::kInviteJoinAck;
    default:
        return GroupFrameKind::kNone;
    }
}

/* ---------------- GroupSyncMux ---------------- */

SyncChannelMux::~SyncChannelMux()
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

void SyncChannelMux::bind_group(GroupChangeBroadcaster& broadcaster,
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

void SyncChannelMux::bind_permissions(PermissionChangeBroadcaster& broadcaster,
                                      PermissionChangeApplier& applier)
{
    perms_broadcaster_ = &broadcaster;
    perms_applier_ = &applier;

    broadcaster.set_change_sink(
        [this](const std::string& peer_id, const PermissionChange& change) {
            send_to_peer(peer_id, encode_permission_change(change));
        });
    broadcaster.set_snapshot_sink(
        [this](const std::string& peer_id,
               const DevicePermissionStore::Snapshot& snapshot) {
            send_to_peer(peer_id, encode_permission_snapshot(snapshot));
        });
    // 补档请求无载荷（单表无键）：applier 缺口即向来源整表反查
    applier.set_snapshot_requester(
        [this](const std::string& from_peer) {
            send_to_peer(from_peer, encode_permission_snapshot_request());
        });
}

void SyncChannelMux::bind_invites(InviteJoinHandler handler)
{
    invite_handler_ = std::move(handler);
}

void SyncChannelMux::bind_invite_acks(InviteJoinAckSink sink)
{
    ack_sink_ = std::move(sink);
}

bool SyncChannelMux::send_invite_join(const std::string& peer_id,
                                      const InviteJoinRequest& request)
{
    // 通道在位即发出；实际送达由 ack 面确认
    return send_to_peer(peer_id, encode_invite_join_request(request));
}

bool SyncChannelMux::attach(const std::string& peer_id,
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

void SyncChannelMux::detach(const std::string& peer_id)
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

std::vector<std::string> SyncChannelMux::attached_peers() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<std::string> out;
    out.reserve(pumps_.size());
    for (const std::unique_ptr<Pump>& pump : pumps_) {
        out.push_back(pump->peer_id);
    }
    return out;
}

void SyncChannelMux::pump_loop(Pump& pump)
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

void SyncChannelMux::handle_frame(const Pump& pump, const std::string& frame)
{
    switch (group_frame_kind(frame)) {
    case GroupFrameKind::kChange: {
        GroupChange change;
        if (broadcaster_ && applier_ && decode_group_change(frame, change)) {
            applier_->receive(change, pump.peer_id);
        }
        break;
    }
    case GroupFrameKind::kSnapshot: {
        DeviceGroupState state;
        if (applier_ && decode_group_snapshot(frame, state)) {
            applier_->receive_snapshot(state);
        }
        break;
    }
    case GroupFrameKind::kSnapshotRequest: {
        std::string group_id;
        if (broadcaster_ && decode_snapshot_request(frame, group_id)) {
            broadcaster_->send_snapshot(pump.peer_id, group_id);
        }
        break;
    }
    case GroupFrameKind::kPermChange: {
        PermissionChange change;
        if (perms_applier_ && decode_permission_change(frame, change)) {
            perms_applier_->receive(change, pump.peer_id);
        }
        break;
    }
    case GroupFrameKind::kPermSnapshot: {
        DevicePermissionStore::Snapshot state;
        if (perms_applier_ && decode_permission_snapshot(frame, state)) {
            perms_applier_->receive_snapshot(state);
        }
        break;
    }
    case GroupFrameKind::kPermSnapshotRequest: {
        if (perms_broadcaster_ && decode_permission_snapshot_request(frame)) {
            perms_broadcaster_->send_snapshot(pump.peer_id);
        }
        break;
    }
    case GroupFrameKind::kInviteJoinRequest: {
        InviteJoinRequest request;
        if (invite_handler_ && decode_invite_join_request(frame, request)) {
            const InviteJoinAck ack = invite_handler_(request, pump.peer_id);
            send_to_peer(pump.peer_id, encode_invite_join_ack(ack));
        }
        break;
    }
    case GroupFrameKind::kInviteJoinAck: {
        InviteJoinAck ack;
        if (ack_sink_ && decode_invite_join_ack(frame, ack)) {
            ack_sink_(ack, pump.peer_id);
        }
        break;
    }
    case GroupFrameKind::kNone:
    default:
        break;  // 非同步帧 / 解不开：丢弃不入账
    }
}

bool SyncChannelMux::send_to_peer(const std::string& peer_id,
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
        return true;
    }
    return false;
}

} // namespace falcon::net
