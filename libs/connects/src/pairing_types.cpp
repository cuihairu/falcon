/**
 * @file pairing_types.cpp
 * @brief Pairing/display helpers moved out of the legacy net switch (DLC-107f)
 *
 * Declarations stay in falcon/protocols/net/{pairing_protocol,device_id}.hpp;
 * the definitions live here so callers (the daemon) link without
 * FALCON_ENABLE_PROTOCOLS_NET.
 */

#include <falcon/protocols/net/device_id.hpp>
#include <falcon/protocols/net/pairing_protocol.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>

namespace falcon::net {
namespace {

std::int64_t system_now_seconds()
{
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

std::string normalize_code_local(const std::string& input)
{
    std::string out;
    out.reserve(input.size());
    for (unsigned char c : input) {
        if (std::isalnum(c)) out.push_back(static_cast<char>(std::toupper(c)));
    }
    return out;
}


const char* const kCrockfordAlphabet = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";

int crockford_decode(char c)
{
    switch (c) {
    case '0': case 'O': case 'o': return 0;
    case '1': case 'I': case 'i': case 'L': case 'l': return 1;
    case '2': return 2;
    case '3': return 3;
    case '4': return 4;
    case '5': return 5;
    case '6': return 6;
    case '7': return 7;
    case '8': return 8;
    case '9': return 9;
    case 'A': case 'a': return 10;
    case 'B': case 'b': return 11;
    case 'C': case 'c': return 12;
    case 'D': case 'd': return 13;
    case 'E': case 'e': return 14;
    case 'F': case 'f': return 15;
    case 'G': case 'g': return 16;
    case 'H': case 'h': return 17;
    case 'J': case 'j': return 18;
    case 'K': case 'k': return 19;
    case 'M': case 'm': return 20;
    case 'N': case 'n': return 21;
    case 'P': case 'p': return 22;
    case 'Q': case 'q': return 23;
    case 'R': case 'r': return 24;
    case 'S': case 's': return 25;
    case 'T': case 't': return 26;
    case 'V': case 'v': return 27;
    case 'W': case 'w': return 28;
    case 'X': case 'x': return 29;
    case 'Y': case 'y': return 30;
    case 'Z': case 'z': return 31;
    default: return -1;
    }
}

std::string crockford_encode(const uint8_t* data, std::size_t len)
{
    // 160 bit → 32 字符（每字符 5 bit）
    std::string out;
    out.reserve(32);
    uint32_t buffer = 0;
    int bits = 0;
    for (std::size_t i = 0; i < len; ++i) {
        buffer = (buffer << 8) | data[i];
        bits += 8;
        while (bits >= 5) {
            bits -= 5;
            out += kCrockfordAlphabet[(buffer >> bits) & 0x1F];
        }
    }
    if (bits > 0) {
        out += kCrockfordAlphabet[(buffer << (5 - bits)) & 0x1F];
    }
    return out;
}

/// 简单校验函数：模 31 加权（避免 Base32 5bit 对齐复杂度），捕获
/// 单字符替换；相邻交换由加权位置区分捕获。非密码学校验——仅防手误。
uint8_t display_checksum(const std::string& body10)
{
    uint32_t sum = 0;
    for (std::size_t i = 0; i < body10.size(); ++i) {
        const int v = crockford_decode(body10[i]);
        sum = (sum * 32 + static_cast<uint32_t>(v)) % 991; // 991 素数
    }
    return static_cast<uint8_t>(sum % 32);
}
} // namespace

std::string pairing_error_message(PairingError error)
{
    switch (error) {
    case PairingError::kOk: return "ok";
    case PairingError::kBadCodeFormat: return "pairing code format is invalid";
    case PairingError::kNoLiveSession: return "no pairing session for this code";
    case PairingError::kExpired: return "pairing code expired";
    case PairingError::kAlreadyUsed: return "pairing code already used";
    case PairingError::kAttemptsExhausted: return "too many failed attempts; code locked";
    case PairingError::kAbortedByPeer: return "peer aborted the pairing";
    case PairingError::kBadFrame: return "malformed protocol frame";
    case PairingError::kBadVersion: return "protocol version mismatch";
    case PairingError::kWrongState: return "unexpected frame for current pairing state";
    case PairingError::kReplay: return "pairing session already finished";
    case PairingError::kInvalidPoint: return "peer share is not a valid curve point";
    case PairingError::kIdentitySharedSecret: return "shared secret collapsed to identity";
    case PairingError::kConfirmationFailed: return "key confirmation failed (wrong code?)";
    case PairingError::kIdentityRejected: return "peer identity signature rejected";
    case PairingError::kCrypto: return "cryptographic operation failed";
    }
    return "unknown pairing error";
}

// ---------------------------------------------------------------------------

PairingCodeBoard::PairingCodeBoard()
    : PairingCodeBoard(Policy{}, {})
{
}

PairingCodeBoard::PairingCodeBoard(Policy policy, std::function<std::int64_t()> now)
    : policy_(policy), now_(std::move(now))
{
    if (!now_) {
        now_ = system_now_seconds;
    }
    if (policy_.ttl_seconds <= 0) {
        policy_.ttl_seconds = 1;
    }
    if (policy_.max_attempts < 0) {
        policy_.max_attempts = 0;
    }
}

void PairingCodeBoard::issue(const std::string& code)
{
    const std::string normalized = normalize_code_local(code);
    if (normalized.empty()) {
        return;
    }
    Window window;
    window.expires_at = now_() + policy_.ttl_seconds;
    for (auto& entry : windows_) {
        if (entry.first == normalized) {
            entry.second = window; // re-issue refreshes the deadline
            return;
        }
    }
    windows_.emplace_back(normalized, window);
}

PairingError PairingCodeBoard::admit(const std::string& typed,
                                     std::string& normalized_out) const
{
    const std::string normalized = normalize_code_local(typed);
    if (normalized.empty()) {
        return PairingError::kBadCodeFormat;
    }
    const Window* window = nullptr;
    for (const auto& entry : windows_) {
        if (entry.first == normalized) {
            window = &entry.second;
            break;
        }
    }
    if (!window) {
        return PairingError::kNoLiveSession;
    }
    if (window->used) {
        return PairingError::kAlreadyUsed;
    }
    if (now_() > window->expires_at) {
        return PairingError::kExpired;
    }
    if (window->failed_attempts >= policy_.max_attempts) {
        return PairingError::kAttemptsExhausted;
    }
    normalized_out = normalized;
    return PairingError::kOk;
}

void PairingCodeBoard::consume(const std::string& normalized)
{
    const std::string key = normalize_code_local(normalized);
    for (auto& entry : windows_) {
        if (entry.first == key) {
            entry.second.used = true;
            return;
        }
    }
}

void PairingCodeBoard::register_failure(const std::string& normalized)
{
    const std::string key = normalize_code_local(normalized);
    for (auto& entry : windows_) {
        if (entry.first == key) {
            ++entry.second.failed_attempts;
            return;
        }
    }
}

bool PairingCodeBoard::is_live(const std::string& normalized) const
{
    std::string ignored;
    return admit(normalized, ignored) == PairingError::kOk;
}


std::string device_display_code(const std::array<uint8_t, kDeviceIdBytes>& public_key)
{
    // 前 16 字节 = 128 bit 前缀 → 26 字符；取前 10 位作展示 + 2 位校验
    const std::string full = crockford_encode(public_key.data(), 16);
    const std::string body = full.substr(0, 10);
    const uint8_t check = display_checksum(body);
    const std::string check_s = std::string(1, kCrockfordAlphabet[check >> 3])
        + kCrockfordAlphabet[(check & 0x07) << 2];
    // 分组 FLCN-XXXXX-XXXXX-XX
    std::string out = "FLCN-";
    out += body.substr(0, 5);
    out += '-';
    out += body.substr(5, 5);
    out += '-';
    out += check_s;
    return out;
}

bool parse_display_code(const std::string& code, std::array<uint8_t, 16>& prefix_out)
{
    // 抄写容错：剥空白/连字符/FLCN 前缀，收 12 字符
    std::string clean;
    clean.reserve(12);
    for (char c : code) {
        if (c == '-' || c == ' ' || std::isspace(static_cast<unsigned char>(c))) {
            continue;
        }
        clean += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    }
    if (clean.rfind("FLCN", 0) == 0) {
        clean = clean.substr(4);
    }
    if (clean.size() != 12) {
        return false;
    }
    const std::string body = clean.substr(0, 10);
    const std::string check = clean.substr(10, 2);
    if (display_checksum(body) != static_cast<uint8_t>(
            (crockford_decode(check[0]) << 3)
            | (crockford_decode(check[1]) >> 2))) {
        return false;
    }
    // 10 字符 = 50 bit → 不足 7 字节；前缀仅 80 bit 有效
    std::fill(prefix_out.begin(), prefix_out.end(), 0);
    uint64_t buffer = 0;
    int bits = 0;
    std::size_t byte_i = 0;
    for (char c : body) {
        buffer = (buffer << 5) | static_cast<uint64_t>(crockford_decode(c));
        bits += 5;
        while (bits >= 8 && byte_i < prefix_out.size()) {
            bits -= 8;
            prefix_out[byte_i++] = static_cast<uint8_t>((buffer >> bits) & 0xFF);
        }
    }
    return byte_i >= 6; // 10 字符 → 6 字节整 + 余 2 bit
}
} // namespace falcon::net
