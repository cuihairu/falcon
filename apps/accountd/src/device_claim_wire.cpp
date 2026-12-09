/**
 * @file device_claim_wire.cpp
 * @brief 设备声明线上编码实现（todo ACC-SRV-006）
 *
 * @author Falcon Team
 * @date 2025-12-27
 */

#include "falcon/accountd/device_claim_wire.hpp"

#include "jwt.hpp"

#include <nlohmann/json.hpp>

#include <cstring>

namespace falcon::accountd {

namespace {

using nlohmann::json;

std::string field(const json& object, const char* key)
{
    const auto it = object.find(key);
    return it != object.end() && it->is_string() ? it->get<std::string>()
                                                 : std::string{};
}

} // namespace

std::string encode_device_claim(const DeviceClaim& claim)
{
    const json payload = {{"device_id", claim.device_id},
                          {"public_key", claim.public_key_b64url},
                          {"fingerprint", claim.fingerprint},
                          {"nonce", claim.nonce}};
    return std::string(kDeviceClaimHeaderPrefix) +
           base64url_encode(payload.dump()) + "." + claim.signature_b64url;
}

std::optional<DeviceClaim> decode_device_claim(const std::string& header)
{
    const std::size_t prefix_len = std::strlen(kDeviceClaimHeaderPrefix);
    if (header.compare(0, prefix_len, kDeviceClaimHeaderPrefix) != 0) {
        return std::nullopt;
    }
    const std::string rest = header.substr(prefix_len);
    const auto dot = rest.find('.');
    if (dot == std::string::npos) {
        return std::nullopt;
    }
    json payload;
    try {
        payload = json::parse(base64url_decode(rest.substr(0, dot)));
    } catch (const std::exception&) {
        return std::nullopt;
    }
    if (!payload.is_object()) {
        return std::nullopt;
    }
    DeviceClaim claim;
    claim.device_id = field(payload, "device_id");
    claim.public_key_b64url = field(payload, "public_key");
    claim.fingerprint = field(payload, "fingerprint");
    claim.nonce = field(payload, "nonce");
    claim.signature_b64url = rest.substr(dot + 1);
    return claim;
}

} // namespace falcon::accountd
