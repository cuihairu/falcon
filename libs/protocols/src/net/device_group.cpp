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

} // namespace falcon::net
