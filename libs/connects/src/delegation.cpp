#include <falcon/connects/delegation.hpp>

#include <openssl/rand.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <limits>
#include <string>
#include <utility>
#include <vector>

namespace falcon::connects {
namespace {

std::int64_t current_ms(const std::function<std::int64_t()>& now) {
    if (now) return now();
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::uint64_t make_generation() {
    static std::atomic<std::uint64_t> counter{0};
    std::uint64_t value = 0;
    if (RAND_bytes(reinterpret_cast<unsigned char*>(&value), sizeof(value)) != 1) {
        value = static_cast<std::uint64_t>(
                    std::chrono::steady_clock::now().time_since_epoch().count())
                ^ counter.fetch_add(1);
    }
    const auto sequence = counter.fetch_add(1) + 1;
    return value == 0 ? sequence : value;
}

std::string hex_of(const GroupPublicKey& key) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(key.size() * 2);
    for (auto byte : key) {
        out += digits[byte >> 4];
        out += digits[byte & 0x0F];
    }
    return out;
}  // GCOVR_EXCL_LINE

}  // namespace

std::string describe_lease(const FetchLease& lease) {
    return "lease=" + std::to_string(lease.lease_id)
           + " requester=" + hex_of(lease.requester)
           + " assistant=" + hex_of(lease.assistant)
           + " scope=" + lease.scope.url_scope_fingerprint
           + " offset=" + std::to_string(lease.scope.offset)
           + " length=" + std::to_string(lease.scope.length)
           + " expires_at_ms=" + std::to_string(lease.expires_at_ms)
           + " completed_bytes=" + std::to_string(lease.completed_bytes)
           + " grant_version=" + std::to_string(lease.grant_version)
           + " generation=" + std::to_string(lease.authority_generation)
           + " renewals=" + std::to_string(lease.renewals)
           + " revoked=" + (lease.revoked ? "true" : "false");
}

DelegatedFetchAuthority::DelegatedFetchAuthority(PermissionHub& permissions,
                                                 std::chrono::milliseconds ttl,
                                                 Clock now)
    : permissions_(permissions),
      ttl_(ttl),
      now_(std::move(now)),
      generation_(make_generation()) {
    // 租约 ID 带上实例代次，重启后的新权威不会复用旧 ID。
    next_lease_id_ = generation_ == 0 ? 1 : generation_;
}

bool DelegatedFetchAuthority::valid_scope(const FetchScope& scope) {
    if (scope.url_scope_fingerprint.empty() || scope.length == 0) return false;
    return scope.offset
           <= std::numeric_limits<std::uint64_t>::max() - scope.length;
}

ClaimStatus DelegatedFetchAuthority::claim(const GroupPublicKey& requester,
                                           const GroupPublicKey& assistant,
                                           const FetchScope& scope,
                                           FetchLease& out) {
    if (!valid_scope(scope)) return ClaimStatus::kInvalidScope;
    if (!permissions_.authorize(requester, assistant,
                                Capability::kFileTransfer)) {
        return ClaimStatus::kNotAuthorized;
    }

    // 新领取前先清理已被撤权的旧租约：否则撤权后立刻重新授权并用同范围
    // 重派时，旧租约会因“仍活跃”而误判为重复。
    for (auto& existing : leases_) {
        if (!existing.revoked
            && (!permissions_.authorize(existing.requester,
                                        existing.assistant,
                                        Capability::kFileTransfer)
                || existing.grant_version
                       != permissions_.permission_version(
                           existing.requester, existing.assistant))) {
            existing.revoked = true;
        }
    }

    const auto now = current_ms(now_);
    const auto duplicate = std::find_if(
        leases_.begin(), leases_.end(), [&](const FetchLease& lease) {
            return !lease.revoked && lease.expires_at_ms > now
                   && lease.requester == requester
                   && lease.scope.url_scope_fingerprint
                          == scope.url_scope_fingerprint
                   && lease.scope.offset == scope.offset
                   && lease.scope.length == scope.length;
        });
    if (duplicate != leases_.end()) return ClaimStatus::kDuplicateScope;

    FetchLease lease;
    lease.lease_id = next_lease_id_++;
    lease.requester = requester;
    lease.assistant = assistant;
    lease.scope = scope;
    lease.grant_version = permissions_.permission_version(requester, assistant);
    lease.authority_generation = generation_;
    lease.expires_at_ms = now + ttl_.count();
    leases_.push_back(lease);
    out = lease;
    return ClaimStatus::kOk;
}

RenewStatus DelegatedFetchAuthority::renew(
    const GroupPublicKey& assistant, std::uint64_t lease_id,
    std::uint64_t completed_bytes, FetchLease& out) {
    const auto it = std::find_if(
        leases_.begin(), leases_.end(), [&](const FetchLease& lease) {
            return lease.lease_id == lease_id;
        });
    if (it == leases_.end()) return RenewStatus::kNotFound;
    if (it->assistant != assistant || it->revoked) {
        return RenewStatus::kNotAuthorized;
    }
    if (!permissions_.authorize(it->requester, assistant,
                                Capability::kFileTransfer)
        || it->grant_version
               != permissions_.permission_version(it->requester, assistant)
        || it->authority_generation != generation_) {
        it->revoked = true;
        return RenewStatus::kNotAuthorized;
    }

    const auto now = current_ms(now_);
    if (now > it->expires_at_ms) return RenewStatus::kExpired;
    if (completed_bytes <= it->completed_bytes
        || completed_bytes > it->scope.length) {
        return RenewStatus::kInvalidProgress;
    }
    if (it->renewals >= kMaxFetchRenewals) {
        return RenewStatus::kRenewalLimitReached;
    }

    it->completed_bytes = completed_bytes;
    ++it->renewals;
    it->expires_at_ms = now + ttl_.count();
    out = *it;
    return RenewStatus::kOk;
}

bool DelegatedFetchAuthority::is_authorized(
    const GroupPublicKey& assistant, std::uint64_t lease_id) const {
    const auto it = std::find_if(
        leases_.begin(), leases_.end(), [&](const FetchLease& lease) {
            return lease.lease_id == lease_id;
        });
    if (it == leases_.end() || it->assistant != assistant || it->revoked) {
        return false;
    }
    if (current_ms(now_) > it->expires_at_ms) return false;
    if (!permissions_.authorize(it->requester, assistant,
                                Capability::kFileTransfer)
        || it->grant_version
               != permissions_.permission_version(it->requester, assistant)
        || it->authority_generation != generation_) {
        it->revoked = true;
        return false;
    }
    return true;
}

const FetchLease* DelegatedFetchAuthority::find_lease(
    std::uint64_t lease_id) const {
    const auto it = std::find_if(
        leases_.begin(), leases_.end(), [&](const FetchLease& lease) {
            return lease.lease_id == lease_id;
        });
    return it == leases_.end() ? nullptr : &*it;
}

std::vector<FetchLease> DelegatedFetchAuthority::active_leases() const {
    const auto now = current_ms(now_);
    std::vector<FetchLease> out;
    out.reserve(leases_.size());
    for (const auto& lease : leases_) {
        if (!lease.revoked && lease.expires_at_ms > now) out.push_back(lease);
    }
    return out;
}  // GCOVR_EXCL_LINE

}  // namespace falcon::connects
