/**
 * @file challenge_store.cpp
 * @brief 设备挑战 nonce 存储实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "challenge_store.hpp"

#include "crypto_util.hpp"

namespace falcon::accountd {

std::string ChallengeStore::issue(const std::string& fingerprint,
                                  std::int64_t ttl_s)
{
    // 24 字节 CSPRNG → 32 字符 base64url；nonce 只有熵语义，无结构
    const std::string nonce = random_token_base64url(24);
    std::lock_guard<std::mutex> lock(mu_);
    records_[fingerprint] = Record{nonce, clock_.now_s() + ttl_s};
    return nonce;
}

bool ChallengeStore::consume(const std::string& fingerprint,
                             std::string& nonce)
{
    std::lock_guard<std::mutex> lock(mu_);
    const auto it = records_.find(fingerprint);
    if (it == records_.end()) {
        return false;
    }
    const Record rec = it->second;
    records_.erase(it);  // 单次：无论过期与否都摘除
    if (rec.expires_at <= clock_.now_s()) {
        return false;
    }
    nonce = rec.nonce;
    return true;
}

} // namespace falcon::accountd