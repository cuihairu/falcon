/**
 * @file delegation.hpp
 * @brief 受授权的单区间代取与租约续期（DLC-090/DLC-091）
 *
 * 仅当 DLC-077 中请求方对助手显式授予传文件能力，且双方仍是在线互认的
 * 组成员时，助手才能领取一个离线区间。租约只携带范围指纹与 offset/length，
 * 不携带原始 Cookie、认证头、账号凭据或可用于重放的 URL 原文。
 *
 * 本模块不做网络请求；调用方拿到 FetchLease 后再由下载面执行实际区间获取。
 */

#pragma once

#include <falcon/connects/permission.hpp>

#include <chrono>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace falcon::connects {

inline constexpr std::chrono::milliseconds kDelegatedFetchDefaultTtl{60000};
inline constexpr int kMaxFetchRenewals = 2;

enum class ClaimStatus {
    kOk = 0,
    kNotAuthorized,
    kInvalidScope,
    kDuplicateScope,
};

enum class RenewStatus {
    kOk = 0,
    kNotFound,
    kNotAuthorized,
    kExpired,
    kInvalidProgress,
    kRenewalLimitReached,
};

struct FetchScope {
    /// 调用方对 URL/目标资源的单向指纹，不是可直接使用或回放的 URL。
    std::string url_scope_fingerprint;
    std::uint64_t offset = 0;
    std::uint64_t length = 0;
};

struct FetchLease {
    std::uint64_t lease_id = 0;
    GroupPublicKey requester{};
    GroupPublicKey assistant{};
    FetchScope scope;
    std::int64_t expires_at_ms = 0;
    std::uint64_t completed_bytes = 0;
    std::uint64_t grant_version = 0;  ///< 领取时的 DLC-077 授权代次
    std::uint64_t authority_generation = 0;  ///< 签发租约的权威实例代次
    int renewals = 0;
    bool revoked = false;  ///< 一旦观察到授权被撤销即永久失效，重授不能复活旧租约
};

/// 仅输出租约元数据，用于审计/日志；不含任何凭据字段。
std::string describe_lease(const FetchLease& lease);

/**
 * @brief 代取租约签发与校验。非线程安全。
 */
class DelegatedFetchAuthority {
public:
    using Clock = std::function<std::int64_t()>;

    explicit DelegatedFetchAuthority(
        PermissionHub& permissions,
        std::chrono::milliseconds ttl = kDelegatedFetchDefaultTtl,
        Clock now = {});

    ClaimStatus claim(const GroupPublicKey& requester,
                      const GroupPublicKey& assistant,
                      const FetchScope& scope,
                      FetchLease& out);

    /// 有效进度下有限续期；撤权、超时或越界进度均拒绝。
    RenewStatus renew(const GroupPublicKey& assistant,
                      std::uint64_t lease_id,
                      std::uint64_t completed_bytes,
                      FetchLease& out);

    /// 租约未过期、助手匹配，且签发时的授权仍然有效。
    bool is_authorized(const GroupPublicKey& assistant,
                       std::uint64_t lease_id) const;

    std::vector<FetchLease> active_leases() const;

    /// 查找租约（含过期/撤销但仍保留的对象）；不存在返回 nullptr。
    const FetchLease* find_lease(std::uint64_t lease_id) const;

    /// 当前权威实例代次；重启后必然不同，旧租约不得写回。
    std::uint64_t generation() const noexcept { return generation_; }

private:
    static bool valid_scope(const FetchScope& scope);

    PermissionHub& permissions_;
    std::chrono::milliseconds ttl_;
    Clock now_;
    std::uint64_t generation_ = 0;
    std::uint64_t next_lease_id_ = 1;
    // is_authorized 是只读查询，但发现撤权时需要把旧租约永久标记为失效。
    mutable std::vector<FetchLease> leases_;
};

}  // namespace falcon::connects
