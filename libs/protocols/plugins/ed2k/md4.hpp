/**
 * @file md4.hpp
 * @brief MD4 消息摘要（RFC 1320）纯实现（ED2K-003）
 *
 * eD2K 的文件哈希与分块哈希都是 MD4。 OpenSSL 3 需 legacy provider
 * 才提供 MD4（库内拉不起也判不了 provider 可用性），故内联纯实现；
 * 向量经本机 `openssl dgst -md4 -provider legacy` 实测钉死（RFC 1320
 * A.5 同值），并经真 aMule（crypto++）共享文件哈希互通确认。
 *
 * 提供一次性 md4() 与流式 Md4（update/finish）两个面：后者供 peer
 * 客户端按分块边界增量校验收到的数据，不落地整块缓冲。
 *
 * @author Falcon Team
 * @date 2026-12-06
 */

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace falcon {
namespace protocols {
namespace ed2k {

namespace md4_detail {

inline uint32_t rotl(uint32_t v, int s) {
    return (v << s) | (v >> (32 - s));
}

/// 读 64 个报文块并推进四寄存器状态
inline void transform(uint32_t state[4], const uint8_t block[64]) {
    uint32_t x[16];
    for (size_t i = 0; i < 16; ++i) {
        x[i] = static_cast<uint32_t>(block[4 * i]) |
               (static_cast<uint32_t>(block[4 * i + 1]) << 8) |
               (static_cast<uint32_t>(block[4 * i + 2]) << 16) |
               (static_cast<uint32_t>(block[4 * i + 3]) << 24);
    }
    uint32_t a = state[0];
    uint32_t b = state[1];
    uint32_t c = state[2];
    uint32_t d = state[3];

    // Round 1: F(b,c,d) = (b&c)|(~b&d)，移序 3,7,11,19
    for (size_t i = 0; i < 16; ++i) {
        static const int kS[4] = {3, 7, 11, 19};
        const uint32_t t =
            a + ((b & c) | (~b & d)) + x[i];
        a = rotl(t, kS[i % 4]);
        const uint32_t nb = a;
        a = d;
        d = c;
        c = b;
        b = nb;
    }

    // Round 2: G(b,c,d) = (b&c)|(b&d)|(c&d)（按位多数，不可写成算术和：
    // 三位全 1 时算术和给 3、按位或给 1），移序 3,5,9,13，
    // 下标序 0,4,8,12,1,5,9,13,2,6,10,14,3,7,11,15
    for (size_t i = 0; i < 16; ++i) {
        static const int kS[4] = {3, 5, 9, 13};
        static const size_t kK[16] = {0, 4,  8,  12, 1, 5,  9,  13,
                                      2, 6,  10, 14, 3, 7,  11, 15};
        const uint32_t t =
            a + ((b & c) | (b & d) | (c & d)) + x[kK[i]] + 0x5A827999u;
        a = rotl(t, kS[i % 4]);
        const uint32_t nb = a;
        a = d;
        d = c;
        c = b;
        b = nb;
    }

    // Round 3: H(b,c,d) = b^c^d，移序 3,9,11,15，
    // 下标序 0,8,4,12,2,10,6,14,1,9,5,13,3,11,7,15
    for (size_t i = 0; i < 16; ++i) {
        static const int kS[4] = {3, 9, 11, 15};
        static const size_t kK[16] = {0, 8,  4,  12, 2,  10, 6,  14,
                                      1, 9,  5,  13, 3,  11, 7,  15};
        const uint32_t t = a + (b ^ c ^ d) + x[kK[i]] + 0x6ED9EBA1u;
        a = rotl(t, kS[i % 4]);
        const uint32_t nb = a;
        a = d;
        d = c;
        c = b;
        b = nb;
    }

    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

} // namespace md4_detail

/// 流式 MD4：update 任意次，finish 取摘要（finish 后对象不可再用）
class Md4 {
public:
    Md4() { reset(); }

    void reset() {
        state_[0] = 0x67452301u;
        state_[1] = 0xefcdab89u;
        state_[2] = 0x98badcfeu;
        state_[3] = 0x10325476u;
        tail_len_ = 0;
        total_ = 0;
    }

    void update(const uint8_t* data, size_t len) {
        total_ += len;
        while (len > 0) {
            const size_t take = std::min(len, size_t{64} - tail_len_);
            std::memcpy(tail_ + tail_len_, data, take);
            tail_len_ += take;
            data += take;
            len -= take;
            if (tail_len_ == 64) {
                md4_detail::transform(state_, tail_);
                tail_len_ = 0;
            }
        }
    }

    std::array<uint8_t, 16> finish() {
        // 填充不走 update()（不推进 total_）：0x80 + 零 + 64 位小端比特长
        const uint64_t bits = total_ * 8;
        uint8_t last[128] = {};
        std::memcpy(last, tail_, tail_len_);
        last[tail_len_] = 0x80;
        // 长度字段需尾后 ≥ 9 字节：放不进本块则补一整块零
        const size_t cap = tail_len_ + 1 <= 56 ? 64 : 128;
        for (size_t i = 0; i < 8; ++i) {
            last[cap - 8 + i] =
                static_cast<uint8_t>((bits >> (8 * i)) & 0xFFu);
        }
        md4_detail::transform(state_, last);
        if (cap == 128) {
            md4_detail::transform(state_, last + 64);
        }

        std::array<uint8_t, 16> out{};
        for (size_t i = 0; i < 4; ++i) {
            for (size_t j = 0; j < 4; ++j) {
                out[4 * i + j] =
                    static_cast<uint8_t>((state_[i] >> (8 * j)) & 0xFFu);
            }
        }
        return out;
    }

private:
    uint32_t state_[4];
    uint8_t tail_[64];
    size_t tail_len_ = 0;
    uint64_t total_ = 0;
};

/// MD4 摘要（data/len 任意字节序列）
inline std::array<uint8_t, 16> md4(const uint8_t* data, size_t len) {
    Md4 ctx;
    ctx.update(data, len);
    return ctx.finish();
}

inline std::array<uint8_t, 16> md4(const std::vector<uint8_t>& data) {
    return md4(data.data(), data.size());
}

} // namespace ed2k
} // namespace protocols
} // namespace falcon
