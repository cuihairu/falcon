/**
 * @file falcon_id.cpp
 * @brief Falcon ID 生成实现
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "falcon_id.hpp"

#include "crypto_util.hpp"

namespace falcon::accountd {

namespace {
// Crockford Base32：排除 I/L/O/U（0/1 代替 I/L，无 O/U 映射）
constexpr const char* k_crockford = "0123456789ABCDEFGHJKMNPQRSTVWXYZ";
constexpr size_t k_alphabet_size = 32;
}

std::string generate_falcon_id()
{
    // 10 字符 × 5 bit = 50 bit 随机
    std::uint64_t rnd = random_u64();
    char chars[10];
    for (int i = 0; i < 10; ++i) {
        chars[i] = k_crockford[rnd % k_alphabet_size];
        rnd /= k_alphabet_size;
    }
    std::string id = "FLCN-";
    for (int i = 0; i < 10; ++i) {
        id.push_back(chars[static_cast<size_t>(i)]);
        if (i == 4) {
            id.push_back('-');
        }
    }
    return id;
}

bool is_valid_falcon_id_shape(const std::string& id)
{
    // FLCN-XXXXX-XXXXX，X ∈ Crockford 字母表（大小写不敏感）
    if (id.size() != 15 || id.compare(0, 5, "FLCN-") != 0) {
        return false;
    }
    for (int i = 5; i < 15; ++i) {
        if (i == 10) {
            if (id[static_cast<size_t>(i)] != '-') {
                return false;
            }
            continue;
        }
        char c = id[static_cast<size_t>(i)];
        if (c >= 'a' && c <= 'z') {
            c = static_cast<char>(c - 'a' + 'A');
        }
        bool found = false;
        for (size_t k = 0; k < k_alphabet_size; ++k) {
            if (c == k_crockford[k]) {
                found = true;
                break;
            }
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

} // namespace falcon::accountd
