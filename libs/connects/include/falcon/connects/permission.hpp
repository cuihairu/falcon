/**
 * @file permission.hpp
 * @brief 能力授权与权限同步（DLC-077）
 *
 * 在当前成员之间按 (签发者, 被授权者) 记录能力集。授权与撤销都由签发者
 * 签名并带递增序号；每个节点按签发者/主体保存最新记录。权限判定是精确
 * 能力匹配：仅授予传文件不会隐含浏览或任务控制；撤销记录送达后后续调用
 * 一律拒绝。组成员关系（DLC-076）变化时，非成员之间的调用同样被拒绝。
 */

#pragma once

#include <falcon/connects/group.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace falcon::connects {

inline constexpr std::uint32_t kPermissionRecordVersion = 1;

enum class Capability : std::uint32_t {
    kNone = 0,
    kBrowse = 1u << 0,
    kFileTransfer = 1u << 1,
    kTaskControl = 1u << 2,
    /// Member/state synchronisation (legacy mapping; DLC-107e)
    kSync = 1u << 3,
    /// Storage browsing (legacy mapping; DLC-107e)
    kStorageBrowse = 1u << 4,
};

inline constexpr Capability kKnownCapabilities =
    static_cast<Capability>(static_cast<std::uint32_t>(Capability::kBrowse)
                            | static_cast<std::uint32_t>(Capability::kFileTransfer)
                            | static_cast<std::uint32_t>(Capability::kTaskControl)
                            | static_cast<std::uint32_t>(Capability::kSync)
                            | static_cast<std::uint32_t>(Capability::kStorageBrowse));

constexpr Capability operator|(Capability lhs, Capability rhs) {
    return static_cast<Capability>(static_cast<std::uint32_t>(lhs)
                                   | static_cast<std::uint32_t>(rhs));
}

constexpr Capability operator&(Capability lhs, Capability rhs) {
    return static_cast<Capability>(static_cast<std::uint32_t>(lhs)
                                   & static_cast<std::uint32_t>(rhs));
}

/// required 的所有位都必须在 granted 中；空 required 恒为 false。
constexpr bool has_capability(Capability granted, Capability required) {
    return static_cast<std::uint32_t>(required) != 0
           && (static_cast<std::uint32_t>(granted)
               & static_cast<std::uint32_t>(required))
                  == static_cast<std::uint32_t>(required);
}

enum class PermissionRecordKind : std::uint8_t {
    kGrant = 1,
    kRevoke = 2,
};

struct PermissionRecord {
    std::uint32_t version = kPermissionRecordVersion;
    std::uint64_t sequence = 0;
    PermissionRecordKind kind = PermissionRecordKind::kGrant;
    GroupPublicKey issuer_public_key{};
    GroupPublicKey subject_public_key{};
    Capability capabilities = Capability::kNone;
    std::array<std::uint8_t, kIdentitySignatureBytes> signature{};
};

bool make_permission_record(const DeviceIdentity& issuer,
                            PermissionRecordKind kind,
                            const GroupPublicKey& subject_public_key,
                            Capability capabilities,
                            std::uint64_t sequence,
                            PermissionRecord& out);

bool verify_permission_record(const PermissionRecord& record);

/**
 * @brief 单节点权限库。非线程安全。
 */
class PermissionStore {
public:
    /// 应用记录：签发者必须是 roster 当前成员，序号必须大于已应用序号。
    bool apply(const PermissionRecord& record, const GroupRoster& roster);

    /// 判断 subject 对 issuer 是否具备 required 的全部能力。
    bool authorize(const GroupPublicKey& issuer,
                   const GroupPublicKey& subject,
                   Capability required) const;

    std::size_t size() const noexcept { return grants_.size(); }

private:
    struct Grant {
        Capability capabilities = Capability::kNone;
        std::uint64_t sequence = 0;
    };

    std::unordered_map<std::string, Grant> grants_;
};

/**
 * @brief 进程内权限中枢：成员关系复用 DLC-076 的 GroupMembershipHub。
 */
class PermissionHub {
public:
    explicit PermissionHub(const std::vector<DeviceIdentity>& identities);

    GroupMembershipHub& group() { return group_; }
    const GroupMembershipHub& group() const { return group_; }

    bool grant(const GroupPublicKey& issuer,
               const GroupPublicKey& subject,
               Capability capabilities,
               PermissionRecord& out);

    bool revoke(const GroupPublicKey& issuer,
                const GroupPublicKey& subject,
                PermissionRecord& out);

    /// 对指定节点应用记录，并同步给其他在线节点（不递归广播）。
    bool apply_record(const GroupPublicKey& target,
                      const PermissionRecord& record);

    /// 签发者侧权限判定；同时要求双方仍是在线且互认的组成员。
    bool authorize(const GroupPublicKey& issuer,
                   const GroupPublicKey& subject,
                   Capability required) const;

    /// (签发者, 主体) 的授权代次；每次 grant/revoke 递增，用于识别旧租约。
    std::uint64_t permission_version(const GroupPublicKey& issuer,
                                     const GroupPublicKey& subject) const;

private:
    struct Node {
        DeviceIdentity identity;
        PermissionStore store;
        std::unordered_map<std::string, std::uint64_t> versions;
    };

    bool issue(const GroupPublicKey& issuer,
               const GroupPublicKey& subject,
               PermissionRecordKind kind,
               Capability capabilities,
               PermissionRecord& out);

    Node* find_node(const GroupPublicKey& public_key);
    const Node* find_node(const GroupPublicKey& public_key) const;

    GroupMembershipHub group_;
    std::vector<Node> nodes_;
    std::vector<std::uint64_t> next_sequence_;
};

}  // namespace falcon::connects
