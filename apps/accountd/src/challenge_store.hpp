/**
 * @file challenge_store.hpp
 * @brief 设备挑战 nonce 存储（§3.3 challenge/attest）：进程内单发记录，
 *        每指纹同时只保留一个未消费 nonce；判定走注入时钟。
 *        与 RateLimiter 同为进程内形态（§1 已知多实例限制，同一披露）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#pragma once

#include "clock.hpp"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>

namespace falcon::accountd {

class ChallengeStore
{
public:
    explicit ChallengeStore(const Clock& clock) : clock_(clock) {}

    /// 签发：覆盖该指纹的旧记录，返回新 nonce（base64url 文本）
    std::string issue(const std::string& fingerprint, std::int64_t ttl_s);

    /// 消费：取走未过期记录（单次语义）；无记录/已过期 → false
    bool consume(const std::string& fingerprint, std::string& nonce);

private:
    struct Record
    {
        std::string nonce;
        std::int64_t expires_at = 0;
    };

    const Clock& clock_;
    std::mutex mu_;
    std::map<std::string, Record> records_;
};

} // namespace falcon::accountd