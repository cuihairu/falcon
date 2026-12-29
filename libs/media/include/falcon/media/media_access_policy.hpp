/**
 * @file media_access_policy.hpp
 * @brief MED-007 Content 清单层：账号与应用隔离的读取/上传/分享授权
 *
 * 授权按 (tenant, account, app, content_id) 精确绑定；读、上传、节点分享
 * 分别裁决，任何一维不匹配或授权过期/撤销都显式拒绝。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <tuple>

namespace falcon::media {

struct MediaIdentity {
    std::string tenant_id;
    std::string account_id;
    std::string app_id;
};

struct MediaGrant {
    std::string content_id;
    bool may_read = false;
    bool may_upload = false;
    bool may_share_to_swarm = false;
    std::uint64_t expires_at_epoch = 0;
};

enum class MediaAccessDecision {
    Ok,
    InvalidIdentity,
    NoMatchingGrant,
    NoReadGrant,
    NoUploadGrant,
    NoShareGrant,
    ExpiredGrant,
};

struct MediaAccessResult {
    MediaAccessDecision decision = MediaAccessDecision::NoMatchingGrant;
    std::string reason;

    bool ok() const { return decision == MediaAccessDecision::Ok; }
};

class MediaAccessRegistry {
public:
    /// 登记精确授权；空身份字段、空 content_id 或已过期授权一律拒绝。
    bool grant(const MediaIdentity& identity, const MediaGrant& grant);
    void revoke(const MediaIdentity& identity, const std::string& content_id);
    void revoke_all_for_account(const std::string& tenant_id,
                                const std::string& account_id);

    MediaAccessResult check_read(const MediaIdentity& identity,
                                 const std::string& content_id,
                                 std::uint64_t now_epoch) const;
    MediaAccessResult check_upload(const MediaIdentity& identity,
                                   const std::string& content_id,
                                   std::uint64_t now_epoch) const;
    MediaAccessResult check_share(const MediaIdentity& identity,
                                  const std::string& content_id,
                                  std::uint64_t now_epoch) const;

    std::size_t grant_count() const;

private:
    struct Key {
        std::string tenant_id;
        std::string account_id;
        std::string app_id;
        std::string content_id;
        bool operator<(const Key& other) const {
            return std::tie(tenant_id, account_id, app_id, content_id) <
                   std::tie(other.tenant_id, other.account_id, other.app_id,
                            other.content_id);
        }
    };
    static bool valid_identity(const MediaIdentity& identity);
    static std::string identity_key(const MediaIdentity& identity);
    MediaAccessResult check(const MediaIdentity& identity,
                            const std::string& content_id,
                            std::uint64_t now_epoch,
                            bool MediaGrant::*flag,
                            MediaAccessDecision denied_decision) const;

    mutable std::mutex mu_;
    std::map<Key, MediaGrant> grants_;
};

} // namespace falcon::media
