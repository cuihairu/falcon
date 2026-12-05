/**
 * @file device_group.cpp
 * @brief 无主设备组实现——正文见 hpp
 *
 * @author Falcon Team
 * @date 2026-12-05
 */

#include "falcon/protocols/net/device_group.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <random>
#include <set>
#include <stdexcept>

namespace falcon::net {
namespace {

std::string norm_id(const std::string& id)
{
    std::string out;
    out.reserve(id.size());
    for (char c : id) {
        out.push_back(static_cast<char>(
            std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

/// 严格 hex → 字节（偶数长、字符须为 hex 位）；失败返回 false
bool hex_to_bytes(const std::string& hex, std::vector<uint8_t>& out)
{
    if (hex.size() % 2 != 0) {
        return false;
    }
    out.clear();
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        int hi = std::isdigit(static_cast<unsigned char>(hex[i]))
                     ? hex[i] - '0'
                     : (std::tolower(static_cast<unsigned char>(hex[i])) - 'a' + 10);
        int lo = std::isdigit(static_cast<unsigned char>(hex[i + 1]))
                     ? hex[i + 1] - '0'
                     : (std::tolower(static_cast<unsigned char>(hex[i + 1])) - 'a' + 10);
        if (hi < 0 || hi > 15 || lo < 0 || lo > 15) {
            return false;
        }
        out.push_back(static_cast<uint8_t>((hi << 4) | lo));
    }
    return true;
}

void append_hex(std::string& out, const uint8_t* data, std::size_t len)
{
    static const char* kDigits = "0123456789abcdef";
    out.reserve(out.size() + len * 2);
    for (std::size_t i = 0; i < len; ++i) {
        out.push_back(kDigits[data[i] >> 4]);
        out.push_back(kDigits[data[i] & 0x0f]);
    }
}

/// 随机 hex 串（random_device 每次 entropy 抽样直接选字符，与配对码
/// 同姿态：短生命周期不值得常驻引擎）
std::string random_hex(std::size_t nbytes)
{
    std::random_device rd;
    std::uniform_int_distribution<int> dist(0, 15);
    std::string out;
    out.reserve(nbytes * 2);
    for (std::size_t i = 0; i < nbytes * 2; ++i) {
        out.push_back("0123456789abcdef"[static_cast<std::size_t>(dist(rd))]);
    }
    return out;
}

bool member_present(const DeviceGroupState& state, const std::string& device_id)
{
    return std::any_of(state.members.begin(), state.members.end(),
                       [&](const GroupMember& m) { return m.device_id == device_id; });
}

/// 变更链与当前（变更前）成员表的自洽性：actor 在册；kAdd 目标不在册；
/// kRemove 目标在册
bool change_consistent(const DeviceGroupState& state, const GroupChange& change)
{
    if (change.actor_id.empty() || change.member.device_id.empty()) {
        return false;
    }
    if (!member_present(state, change.actor_id)) {
        return false;
    }
    const bool target_present = member_present(state, change.member.device_id);
    return change.op == GroupChange::Op::kAdd ? !target_present : target_present;
}

} // namespace

std::vector<uint8_t> make_invite_payload(const GroupInvite& invite)
{
    // 定界字节分隔字符串字段（device id/码均为 hex，不含 0x00），时间戳
    // 大端 8 字节定长——签发与验签共用同一构造
    std::vector<uint8_t> out;
    const std::string magic = "FGI1";
    out.insert(out.end(), magic.begin(), magic.end());
    out.push_back(0x00);
    out.insert(out.end(), invite.group_id.begin(), invite.group_id.end());
    out.push_back(0x00);
    out.insert(out.end(), invite.code.begin(), invite.code.end());
    out.push_back(0x00);
    out.insert(out.end(), invite.issued_by.begin(), invite.issued_by.end());
    out.push_back(0x00);
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<uint8_t>(
            (static_cast<uint64_t>(invite.created_at) >> shift) & 0xFF));
    }
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<uint8_t>(
            (static_cast<uint64_t>(invite.expires_at) >> shift) & 0xFF));
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* DeviceGroupStore                                                    */
/* ------------------------------------------------------------------ */

DeviceGroupStore::DeviceGroupStore(std::function<std::int64_t()> now)
    : now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
                 })
{
}

DeviceGroupState DeviceGroupStore::create_group(const std::string& name,
                                                const std::string& creator_id,
                                                const std::string& creator_name)
{
    if (name.empty() || creator_id.empty()) {
        throw std::invalid_argument("group name and creator id are required");
    }
    GroupMember creator;
    creator.device_id = norm_id(creator_id);
    creator.name = creator_name;
    creator.joined_at = now_();
    creator.added_by = creator.device_id;

    std::lock_guard<std::mutex> lock(mutex_);
    // 组 id 随机生成，撞库重抽（实际不可能命中，循环只为正确性闭环）
    std::string group_id;
    do {
        group_id = "dg" + random_hex(8);
    } while (groups_.count(group_id) > 0);

    DeviceGroupState state;
    state.group_id = group_id;
    state.name = name;
    state.version = 1;
    state.members.push_back(creator);
    groups_[group_id] = state;
    return state;
}

GroupChange DeviceGroupStore::add_member(const std::string& group_id,
                                         const GroupMember& member,
                                         const std::string& actor_id)
{
    const std::string actor = norm_id(actor_id);
    GroupMember entry = member;
    entry.device_id = norm_id(entry.device_id);
    if (entry.device_id.empty()) {
        throw std::invalid_argument("member device id is required");
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(group_id));
    if (it == groups_.end()) {
        throw std::invalid_argument("unknown group: " + group_id);
    }
    DeviceGroupState& state = it->second;
    if (actor.empty() || !member_present(state, actor)) {
        throw std::invalid_argument("actor is not a member: " + actor);
    }
    if (member_present(state, entry.device_id)) {
        throw std::invalid_argument("member already present: " + entry.device_id);
    }
    if (entry.joined_at <= 0) {
        entry.joined_at = now_();
    }
    if (entry.added_by.empty()) {
        entry.added_by = actor;
    }
    state.members.push_back(entry);
    state.version += 1;

    GroupChange change;
    change.op = GroupChange::Op::kAdd;
    change.group_id = state.group_id;
    change.version = state.version;
    change.member = entry;
    change.actor_id = actor;
    return change;
}

GroupChange DeviceGroupStore::remove_member(const std::string& group_id,
                                            const std::string& device_id,
                                            const std::string& actor_id)
{
    const std::string actor = norm_id(actor_id);
    const std::string target = norm_id(device_id);

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(group_id));
    if (it == groups_.end()) {
        throw std::invalid_argument("unknown group: " + group_id);
    }
    DeviceGroupState& state = it->second;
    if (actor.empty() || !member_present(state, actor)) {
        throw std::invalid_argument("actor is not a member: " + actor);
    }
    if (!member_present(state, target)) {
        throw std::invalid_argument("target is not a member: " + target);
    }
    state.members.erase(
        std::remove_if(state.members.begin(), state.members.end(),
                       [&](const GroupMember& m) { return m.device_id == target; }),
        state.members.end());
    state.version += 1;

    GroupChange change;
    change.op = GroupChange::Op::kRemove;
    change.group_id = state.group_id;
    change.version = state.version;
    change.member.device_id = target;
    change.actor_id = actor;

    // 末位成员被移除 = 组就地解散（本地与远端路径同一确定性规则）
    if (state.members.empty()) {
        groups_.erase(it);
    }
    return change;
}

ApplyChangeStatus DeviceGroupStore::apply_remote_change(const GroupChange& change)
{
    // 结构校验在锁外（纯字段）
    if (change.group_id.empty() || change.version <= 0) {
        return ApplyChangeStatus::kMalformed;
    }
    if (change.op != GroupChange::Op::kAdd && change.op != GroupChange::Op::kRemove) {
        return ApplyChangeStatus::kMalformed;
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(change.group_id));
    if (it == groups_.end()) {
        return ApplyChangeStatus::kUnknownGroup;
    }
    DeviceGroupState& state = it->second;
    // 版本门：不高于本地 = 重投/旧包（幂等）；跳档 = 缺前置变更
    if (change.version <= state.version) {
        return ApplyChangeStatus::kDuplicate;
    }
    if (change.version > state.version + 1) {
        return ApplyChangeStatus::kGap;
    }
    if (change.op == GroupChange::Op::kAdd
            && norm_id(change.member.device_id).empty()) {
        return ApplyChangeStatus::kMalformed;
    }
    // 链自洽性对当前（变更前）成员表校验；不符不入账不推进版本
    GroupChange normalized = change;
    normalized.actor_id = norm_id(change.actor_id);
    normalized.member.device_id = norm_id(change.member.device_id);
    if (!change_consistent(state, normalized)) {
        return ApplyChangeStatus::kMalformed;
    }

    if (change.op == GroupChange::Op::kAdd) {
        state.members.push_back(normalized.member);
    } else {
        state.members.erase(
            std::remove_if(state.members.begin(), state.members.end(),
                           [&](const GroupMember& m) {
                               return m.device_id == normalized.member.device_id;
                           }),
            state.members.end());
    }
    state.version = change.version;

    if (state.members.empty()) {
        groups_.erase(it);
    }
    return ApplyChangeStatus::kApplied;
}

bool DeviceGroupStore::snapshot(const std::string& group_id,
                                DeviceGroupState& out) const
{
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(norm_id(group_id));
    if (it == groups_.end()) {
        return false;
    }
    out = it->second;
    return true;
}

bool DeviceGroupStore::import_snapshot(const DeviceGroupState& state)
{
    // 结构校验：活组恒有非空 id/名/版本与至少一名成员，成员身份唯一
    if (state.group_id.empty() || state.name.empty() || state.version <= 0
            || state.members.empty()) {
        return false;
    }
    std::set<std::string> seen;
    for (const GroupMember& m : state.members) {
        if (m.device_id.empty()) {
            return false;
        }
        if (!seen.insert(m.device_id).second) {
            return false;
        }
    }

    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = groups_.find(state.group_id);
    if (it == groups_.end()) {
        groups_[state.group_id] = state;  // 种子：本地首次见到该组
        return true;
    }
    if (state.version <= it->second.version) {
        return false;  // 旧/同版本快照幂等忽略
    }
    it->second = state;
    return true;
}

std::vector<DeviceGroupState> DeviceGroupStore::groups() const
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<DeviceGroupState> out;
    out.reserve(groups_.size());
    for (const auto& entry : groups_) {
        out.push_back(entry.second);
    }
    return out;
}

/* ------------------------------------------------------------------ */
/* GroupInviteLedger                                                   */
/* ------------------------------------------------------------------ */

GroupInviteLedger::GroupInviteLedger(DeviceGroupStore& groups,
                                     std::function<std::int64_t()> now)
    : groups_(groups),
      now_(now ? std::move(now)
               : [] {
                     return std::chrono::duration_cast<std::chrono::seconds>(
                         std::chrono::system_clock::now().time_since_epoch())
                         .count();
                 })
{
}

InviteIssueResult GroupInviteLedger::issue_invite(
    const std::string& group_id,
    const std::string& issuer_id,
    const std::array<uint8_t, kDeviceSecretBytes>& issuer_secret,
    int ttl_seconds)
{
    if (ttl_seconds <= 0) {
        throw std::invalid_argument("invite ttl must be positive");
    }
    InviteIssueResult result;

    DeviceGroupState state;
    if (!groups_.snapshot(group_id, state)) {
        result.error = InviteIssueError::kUnknownGroup;
        return result;
    }
    const std::string issuer = norm_id(issuer_id);
    if (!member_present(state, issuer)) {
        result.error = InviteIssueError::kNotMember;
        return result;
    }
    // 占有性证明：私钥必须推出签发者所声称的公钥（防冒名签发）
    DeviceIdentity identity;
    if (!ed25519_keypair_from_seed(issuer_secret, identity)) {
        result.error = InviteIssueError::kBadKey;
        return result;
    }
    std::string public_hex;
    append_hex(public_hex, identity.public_key.data(), identity.public_key.size());
    if (public_hex != issuer) {
        result.error = InviteIssueError::kBadKey;
        return result;
    }

    // 撞库重抽必须整份重来：签名覆盖码本身，换码不重签会自相矛盾
    // （验签侧用新码重建载荷即失配）。实际不可能命中，循环只为正确性。
    for (;;) {
        SignedGroupInvite signed_invite;
        signed_invite.invite.group_id = state.group_id;
        signed_invite.invite.code = random_hex(16);
        signed_invite.invite.issued_by = issuer;
        signed_invite.invite.created_at = now_();
        signed_invite.invite.expires_at = signed_invite.invite.created_at + ttl_seconds;
        signed_invite.issuer_public_key = public_hex;

        const std::vector<uint8_t> payload =
            make_invite_payload(signed_invite.invite);
        std::array<uint8_t, 64> signature{};
        if (!ed25519_sign(issuer_secret, payload, signature)) {
            result.error = InviteIssueError::kBadKey;
            return result;
        }
        append_hex(signed_invite.signature, signature.data(), signature.size());

        std::lock_guard<std::mutex> lock(mutex_);
        if (by_code_.count(signed_invite.invite.code) > 0) {
            continue;  // 重抽码 → 下一轮重签
        }
        Record record;
        record.invite = signed_invite;
        by_code_[signed_invite.invite.code] = record;
        result.invite = signed_invite;
        return result;
    }
}

bool GroupInviteLedger::revoke_invite(const std::string& code,
                                      const std::string& actor_id)
{
    const std::string actor = norm_id(actor_id);
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_code_.find(code);
    if (it == by_code_.end() || actor.empty()) {
        return false;
    }
    // actor 必须是目标组在册成员（DDC-009：任意可信成员可撤）
    DeviceGroupState state;
    if (!groups_.snapshot(it->second.invite.invite.group_id, state)
            || !member_present(state, actor)) {
        return false;
    }
    it->second.revoked = true;
    return true;
}

InviteRedeemStatus GroupInviteLedger::redeem_invite(const SignedGroupInvite& invite)
{
    // 结构：字段齐 + hex 合法 + 公钥与签发者一致（身份字段互证）
    std::vector<uint8_t> public_bytes;
    std::vector<uint8_t> signature_bytes;
    const GroupInvite& payload_in = invite.invite;
    if (payload_in.group_id.empty() || payload_in.code.empty()
            || payload_in.issued_by.empty() || invite.issuer_public_key.empty()
            || invite.signature.empty()
            || !hex_to_bytes(norm_id(invite.issuer_public_key), public_bytes)
            || !hex_to_bytes(norm_id(invite.signature), signature_bytes)
            || public_bytes.size() != kDeviceIdBytes
            || signature_bytes.size() != 64
            || norm_id(invite.issuer_public_key) != norm_id(payload_in.issued_by)) {
        return InviteRedeemStatus::kMalformed;
    }
    // 验签：载荷任何一字被改即出局
    std::array<uint8_t, kDeviceIdBytes> public_key{};
    std::copy(public_bytes.begin(), public_bytes.end(), public_key.begin());
    const std::vector<uint8_t> payload = make_invite_payload(payload_in);
    std::array<uint8_t, 64> signature{};
    std::copy(signature_bytes.begin(), signature_bytes.end(), signature.begin());
    if (!ed25519_verify(public_key, payload, signature)) {
        return InviteRedeemStatus::kBadSignature;
    }

    // 台账只消费自己签发的码：一次性记账在本端（跨副本消费记账属
    // DDC-007b/c 同步协议），来历不明的「合法签名」邀请同样拒收
    std::lock_guard<std::mutex> lock(mutex_);
    const auto it = by_code_.find(payload_in.code);
    if (it == by_code_.end()) {
        return InviteRedeemStatus::kMalformed;
    }
    Record& record = it->second;

    // 签发者必须仍是目标组在册成员（成员被移除 → 其未消费邀请即刻失效）
    DeviceGroupState state;
    if (!groups_.snapshot(payload_in.group_id, state)) {
        return InviteRedeemStatus::kUnknownGroup;
    }
    if (!member_present(state, record.invite.invite.issued_by)) {
        return InviteRedeemStatus::kIssuerNotMember;
    }
    if (record.used) {
        return InviteRedeemStatus::kUsed;
    }
    if (record.revoked) {
        return InviteRedeemStatus::kRevoked;
    }
    if (now_() >= payload_in.expires_at) {
        return InviteRedeemStatus::kExpired;
    }
    record.used = true;
    return InviteRedeemStatus::kAccepted;
}

InviteJoinResult join_with_invite(GroupInviteLedger& ledger,
                                  DeviceGroupStore& groups,
                                  const SignedGroupInvite& invite,
                                  const std::string& host_member_id,
                                  const std::string& joining_device_id,
                                  const std::array<uint8_t, kDeviceSecretBytes>& joining_secret,
                                  const std::string& joining_name)
{
    InviteJoinResult result;

    // 1. 加入设备身份占有性证明（先于一切，不烧码）
    const std::string joining = norm_id(joining_device_id);
    DeviceIdentity identity;
    std::string derived_hex;
    if (joining.empty() || !ed25519_keypair_from_seed(joining_secret, identity)) {
        result.error = InviteJoinError::kBadKey;
        return result;
    }
    append_hex(derived_hex, identity.public_key.data(), identity.public_key.size());
    if (derived_hex != joining) {
        result.error = InviteJoinError::kBadKey;
        return result;
    }

    // 2. 目标组/主持成员/重入预检（同样不烧码）
    DeviceGroupState state;
    if (!groups.snapshot(invite.invite.group_id, state)) {
        result.error = InviteJoinError::kUnknownGroup;
        return result;
    }
    const std::string host = norm_id(host_member_id);
    if (!member_present(state, host)) {
        result.error = InviteJoinError::kHostNotMember;
        return result;
    }
    if (member_present(state, joining)) {
        result.error = InviteJoinError::kAlreadyMember;
        return result;
    }

    // 3. 邀请消费校验（验签/签发者在册/时效/一次性）
    InviteRedeemStatus redeem = ledger.redeem_invite(invite);
    if (redeem != InviteRedeemStatus::kAccepted) {
        switch (redeem) {
            case InviteRedeemStatus::kMalformed:       result.error = InviteJoinError::kMalformed; break;
            case InviteRedeemStatus::kBadSignature:    result.error = InviteJoinError::kBadSignature; break;
            case InviteRedeemStatus::kUnknownGroup:    result.error = InviteJoinError::kUnknownGroup; break;
            case InviteRedeemStatus::kIssuerNotMember: result.error = InviteJoinError::kIssuerNotMember; break;
            case InviteRedeemStatus::kExpired:         result.error = InviteJoinError::kExpired; break;
            case InviteRedeemStatus::kRevoked:         result.error = InviteJoinError::kRevoked; break;
            case InviteRedeemStatus::kUsed:            result.error = InviteJoinError::kUsed; break;
            case InviteRedeemStatus::kAccepted:        break;  // 不可达
        }
        return result;
    }

    // 4. 入账：成员只落在 invite.group_id，actor = 主持成员
    GroupMember member;
    member.device_id = joining;
    member.name = joining_name;
    member.added_by = host;  // joined_at 留 0：add_member 以时钟源回填
    result.change = groups.add_member(invite.invite.group_id, member, host);
    return result;
}

} // namespace falcon::net
