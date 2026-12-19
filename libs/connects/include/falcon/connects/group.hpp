/**
 * @file group.hpp
 * @brief 组成员与撤销传播（DLC-076）
 *
 * 无账号节点以 Ed25519 公钥标识成员。成员变更由当前成员签发带序号的
 * GroupRecord；每个 roster 按签发者记录已应用序号，重放记录被拒绝。
 * 撤销记录在本库内同步给在线节点；离线节点不会收到，恢复后需重新取得
 * 更新记录，不能凭旧成员身份发起同步。
 *
 * 本模块只做成员集合与记录传播的状态机，不负责真实网络投递。
 */

#pragma once

#include <falcon/connects/identity.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon::connects {

inline constexpr std::uint32_t kGroupRecordVersion = 1;

using GroupPublicKey = std::array<std::uint8_t, kIdentityKeyBytes>;

enum class GroupRecordKind : std::uint8_t {
    kAdd = 1,
    kRemove = 2,
};

struct GroupRecord {
    std::uint32_t version = kGroupRecordVersion;
    std::uint64_t sequence = 0;
    GroupRecordKind kind = GroupRecordKind::kAdd;
    GroupPublicKey issuer_public_key{};
    GroupPublicKey subject_public_key{};
    std::array<std::uint8_t, kIdentitySignatureBytes> signature{};
};

/// 由签发者身份构造并签名成员记录；空身份或序号 0 返回 false。
bool make_group_record(const DeviceIdentity& issuer,
                       GroupRecordKind kind,
                       const GroupPublicKey& subject_public_key,
                       std::uint64_t sequence,
                       GroupRecord& out);

/// 验签并检查版本；不检查签发者是否仍为成员（由 GroupRoster::apply 决定）。
bool verify_group_record(const GroupRecord& record);

/**
 * @brief 单节点成员名册。非线程安全。
 */
class GroupRoster {
public:
    explicit GroupRoster(GroupPublicKey local_public_key);

    /// 初始成员集合；本地成员始终包含在内。
    bool bootstrap(const std::vector<GroupPublicKey>& initial_members);

    /// 应用成员记录；签发者必须仍是成员，且序号必须大于已应用序号。
    bool apply(const GroupRecord& record);

    bool is_member(const GroupPublicKey& public_key) const;
    bool is_local(const GroupPublicKey& public_key) const;
    bool can_sync(const GroupPublicKey& public_key) const;

    std::size_t size() const noexcept { return members_.size(); }
    std::vector<GroupPublicKey> members() const;

private:
    GroupPublicKey local_public_key_;
    std::vector<GroupPublicKey> members_;
    std::unordered_map<std::string, std::uint64_t> last_sequence_;
};

struct GroupSyncDelivery {
    GroupPublicKey from{};
    GroupPublicKey to{};
    std::vector<std::uint8_t> payload;
};

/**
 * @brief 进程内成员变更/同步中枢：用于验证离线与撤销传播语义。
 */
class GroupMembershipHub {
public:
    explicit GroupMembershipHub(const std::vector<DeviceIdentity>& identities);

    bool set_online(const GroupPublicKey& public_key, bool online);
    bool is_online(const GroupPublicKey& public_key) const;

    /// 签发移除记录：本地应用一次，并直接同步给其他在线节点。
    bool issue_removal(const GroupPublicKey& issuer,
                       const GroupPublicKey& subject,
                       GroupRecord& out);

    /// 对指定节点应用记录，并同步给其他在线节点（不递归广播）。
    bool apply_record(const GroupPublicKey& target, const GroupRecord& record);

    /// 发送同步负载；仅投递给双向互认且在线的节点，返回投递份数。
    std::size_t broadcast_sync(const GroupPublicKey& from,
                               const std::vector<std::uint8_t>& payload);

    bool can_sync(const GroupPublicKey& from, const GroupPublicKey& to) const;

    const GroupRoster& roster(const GroupPublicKey& public_key) const;
    const std::vector<GroupSyncDelivery>& deliveries() const {
        return deliveries_;
    }
    std::size_t delivery_count(const GroupPublicKey& to) const;

private:
    struct Node {
        DeviceIdentity identity;
        GroupRoster roster;
        bool online = true;
        std::uint64_t next_sequence = 1;
    };

    Node* find_node(const GroupPublicKey& public_key);
    const Node* find_node(const GroupPublicKey& public_key) const;

    std::vector<Node> nodes_;
    std::vector<GroupSyncDelivery> deliveries_;
};

}  // namespace falcon::connects
