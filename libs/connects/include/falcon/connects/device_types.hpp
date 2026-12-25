/**
 * @file device_types.hpp
 * @brief Device group/permission wire types shared with connects (DLC-107h)
 *
 * Moved out of protocols/net so the legacy interconnect implementation can be
 * deleted without breaking callers. The namespace stays falcon::net for
 * compatibility with persisted ledgers and existing wire frames.
 */

#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>
#include <string>
#include <vector>

namespace falcon::net {

struct GroupMember {
    std::string device_id;       ///< 成员设备身份（64 hex 小写）
    std::string name;            ///< 显示名（可空）
    std::int64_t joined_at = 0;  ///< 入组时刻（epoch 秒）
    std::string added_by;        ///< 邀入成员 device_id（创建者自加入时同 device_id）
};

struct GroupChange {
    enum class Op { kAdd = 0, kRemove };

    Op op = Op::kAdd;
    std::string group_id;
    /// 本变更**应用后**的成员表版本（从 1 起；版本门以此为序）
    std::int64_t version = 0;
    /// kAdd：完整新成员；kRemove：只用 device_id
    GroupMember member;
    /// 发起变更的成员（无主模型：任意在册成员，不限角色）
    std::string actor_id;
};

enum class ApplyChangeStatus {
    kApplied = 0,    ///< 已入账，本地版本推进
    kDuplicate,      ///< 版本不高于本地（重投/旧包），幂等忽略
    kGap,            ///< 版本跳档，本地缺前置变更（向同伴拉快照补齐）
    kUnknownGroup,   ///< 本地无此组（可经快照导入种子补齐）
    kMalformed,      ///< 链上自相矛盾（加已在册成员/删不在册成员/字段缺失/非在册 actor）——不入账不推进版本
    kFork,           ///< 版本相同而内容指纹不同（离线并发分叉，DDC-012）——不入账不推进版本
};

struct DeviceGroupState {
    std::string group_id;
    std::string name;
    /// 成员表版本（每次成员变更 +1，创建即 1）
    std::int64_t version = 0;
    std::vector<GroupMember> members;
};

enum class DeviceCapability {
    kSync = 0,        ///< 成员表/状态同步（todo DDC-008）
    kFileTransfer,    ///< 文件传送（todo DDC-008a）
    kNasTaskManage,   ///< NAS 任务管理（todo DDC-008b）
    kStorageBrowse,   ///< 存储浏览（todo DDC-008c）
};

struct DeviceGrant {
    std::string peer_id;  ///< 获准设备（64 hex 小写）
    DeviceCapability capability = DeviceCapability::kSync;
    std::int64_t granted_at = 0;  ///< 授予时刻（epoch 秒）
    std::string granted_by;  ///< 授权发起方 device_id（目标设备自身或共同持有终端）
};

struct PermissionChange {
    enum class Op { kGrant = 0, kRevoke };

    Op op = Op::kGrant;
    std::string peer_id;
    DeviceCapability capability = DeviceCapability::kSync;
    /// 本变更**应用后**的授权表版本（从 1 起；版本门以此为序）
    std::int64_t version = 0;
    /// 发起变更的设备（目标设备自身或共同持有终端）
    std::string actor_id;
    std::int64_t at = 0;  ///< 变更时刻（epoch 秒）
};

enum class ApplyPermissionStatus {
    kApplied = 0,   ///< 已入账，本地版本推进
    kDuplicate,     ///< 版本不高于本地（重投/旧包），幂等忽略
    kGap,           ///< 版本跳档，本地缺前置变更（向同伴拉快照补齐）
    kMalformed,     ///< 字段非法 / 链上自相矛盾——不入账不推进版本
};


// ---------------------------------------------------------------------------
// Pairing surface (declarations only; implementations live in
// connects/src/pairing_types.cpp).
// ---------------------------------------------------------------------------

inline constexpr std::size_t kDeviceIdBytes = 32;
inline constexpr std::size_t kDeviceSecretBytes = 32;

enum class PairingError {
    kOk = 0,
    kBadCodeFormat,
    kNoLiveSession,
    kExpired,
    kAlreadyUsed,
    kAttemptsExhausted,
    kAbortedByPeer,
    kBadFrame,
    kBadVersion,
    kWrongState,
    kReplay,
    kInvalidPoint,
    kIdentitySharedSecret,
    kConfirmationFailed,
    kIdentityRejected,
    kCrypto,
};

std::string pairing_error_message(PairingError error);

struct PairingIdentityKey {
    std::array<uint8_t, kDeviceIdBytes> public_key{};
    std::array<uint8_t, kDeviceSecretBytes> secret_key{};
};

class PairingCodeBoard {
public:
    struct Policy {
        int ttl_seconds = 120;
        int max_attempts = 3;
    };

    PairingCodeBoard();
    explicit PairingCodeBoard(Policy policy, std::function<std::int64_t()> now = {});

    void issue(const std::string& code);
    PairingError admit(const std::string& typed, std::string& normalized_out) const;
    void consume(const std::string& normalized);
    void register_failure(const std::string& normalized);
    bool is_live(const std::string& normalized) const;

private:
    struct Window {
        std::int64_t expires_at = 0;
        bool used = false;
        int failed_attempts = 0;
    };
    Policy policy_;
    std::function<std::int64_t()> now_;
    std::vector<std::pair<std::string, Window>> windows_;
};

std::string device_display_code(const std::array<uint8_t, kDeviceIdBytes>& public_key);
bool parse_display_code(const std::string& code, std::array<uint8_t, 16>& prefix_out);

} // namespace falcon::net
