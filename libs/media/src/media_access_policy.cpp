#include <falcon/media/media_access_policy.hpp>

#include <utility>

namespace falcon::media {

bool MediaAccessRegistry::valid_identity(const MediaIdentity& identity) {
    return !identity.tenant_id.empty() && !identity.account_id.empty() &&
           !identity.app_id.empty();
}

std::string MediaAccessRegistry::identity_key(const MediaIdentity& identity) {
    return identity.tenant_id + "|" + identity.account_id + "|" + identity.app_id;
}

bool MediaAccessRegistry::grant(const MediaIdentity& identity,
                                const MediaGrant& content_grant) {
    if (!valid_identity(identity) || content_grant.content_id.empty() ||
        content_grant.content_id.find('*') != std::string::npos ||
        content_grant.expires_at_epoch == 0) {
        return false;
    }
    std::lock_guard<std::mutex> lock(mu_);
    grants_[Key{identity.tenant_id, identity.account_id, identity.app_id,
                content_grant.content_id}] = content_grant;
    return true;
}

void MediaAccessRegistry::revoke(const MediaIdentity& identity,
                                 const std::string& content_id) {
    std::lock_guard<std::mutex> lock(mu_);
    grants_.erase(Key{identity.tenant_id, identity.account_id, identity.app_id,
                      content_id});
}

void MediaAccessRegistry::revoke_all_for_account(const std::string& tenant_id,
                                                 const std::string& account_id) {
    std::lock_guard<std::mutex> lock(mu_);
    for (auto it = grants_.begin(); it != grants_.end();) {
        if (it->first.tenant_id == tenant_id && it->first.account_id == account_id) {
            it = grants_.erase(it);
        } else {
            ++it;
        }
    }
}

MediaAccessResult MediaAccessRegistry::check(const MediaIdentity& identity,
                                             const std::string& content_id,
                                             std::uint64_t now_epoch,
                                             bool MediaGrant::*flag,
                                             MediaAccessDecision denied_decision) const {
    if (!valid_identity(identity)) {
        return {MediaAccessDecision::InvalidIdentity, "tenant/account/app identity required"};
    }
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = grants_.find(Key{identity.tenant_id, identity.account_id,
                                     identity.app_id, content_id});
    if (it == grants_.end()) {
        return {MediaAccessDecision::NoMatchingGrant,
                "no grant for (" + identity_key(identity) + ", " + content_id + ")"};
    }
    if (it->second.expires_at_epoch <= now_epoch) {
        return {MediaAccessDecision::ExpiredGrant, "grant has expired"};
    }
    if (!(it->second.*flag)) {
        return {denied_decision, "grant does not allow this operation"};
    }
    return {MediaAccessDecision::Ok, "authorized"};
}

MediaAccessResult MediaAccessRegistry::check_read(const MediaIdentity& identity,
                                                  const std::string& content_id,
                                                  std::uint64_t now_epoch) const {
    return check(identity, content_id, now_epoch, &MediaGrant::may_read,
                 MediaAccessDecision::NoReadGrant);
}

MediaAccessResult MediaAccessRegistry::check_upload(const MediaIdentity& identity,
                                                    const std::string& content_id,
                                                    std::uint64_t now_epoch) const {
    return check(identity, content_id, now_epoch, &MediaGrant::may_upload,
                 MediaAccessDecision::NoUploadGrant);
}

MediaAccessResult MediaAccessRegistry::check_share(const MediaIdentity& identity,
                                                   const std::string& content_id,
                                                   std::uint64_t now_epoch) const {
    return check(identity, content_id, now_epoch, &MediaGrant::may_share_to_swarm,
                 MediaAccessDecision::NoShareGrant);
}

std::size_t MediaAccessRegistry::grant_count() const {
    std::lock_guard<std::mutex> lock(mu_);
    return grants_.size();
}

} // namespace falcon::media
