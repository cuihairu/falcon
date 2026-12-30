/**
 * @file password_manager.cpp
 * @brief Password manager implementation
 * @author Falcon Team
 * @date 2025-12-21
 */

#include <falcon/password_manager.hpp>
#include <falcon/logger.hpp>

#if FALCON_FAILURE_INJECTION
#include <falcon/detail/injection.hpp>
#endif
#include <iostream>
#include <chrono>
#include <random>
#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <cstdlib>
#include <cstdint>

#ifdef _WIN32
// Windows headers define min/max macros that conflict with std::min/std::max
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <termios.h>
#include <unistd.h>
#endif

#if __has_include(<openssl/rand.h>) && __has_include(<openssl/evp.h>)
#include <openssl/rand.h>
#include <openssl/evp.h>
#include <openssl/sha.h>
#define FALCON_PASSWORD_USE_OPENSSL 1
#else
#define FALCON_PASSWORD_USE_OPENSSL 0
#endif

namespace falcon {

namespace {

// ---- Master password derivation parameters --------------------------------
// PBKDF2-HMAC-SHA256 iteration count: OWASP 2023 recommends 600k for most
// passwords; 210k keeps startup latency acceptable on weaker hardware while
// remaining orders of magnitude stronger than the old single-round SHA-256.
constexpr std::uint32_t kPbkdf2Iterations = 210000;
constexpr std::size_t kKeyLen = 32;

// File format: 4-byte magic + 1-byte version + 4-byte big-endian iteration
// count + 32-byte salt + 32-byte hash. The legacy format (no magic, raw
// 64-byte salt+hash) stays readable and is migrated in place on verification.
constexpr char kHashMagic[4] = {'F', 'P', 'W', '2'};
constexpr std::uint8_t kHashVersion = 1;

bool random_bytes(unsigned char* out, size_t len) {
#if FALCON_FAILURE_INJECTION
    if (falcon::detail::inject_failure(falcon::detail::InjectPoint::PasswordRandomSalt)) {
        return false;
    }
#endif
#if FALCON_PASSWORD_USE_OPENSSL
    return RAND_bytes(out, static_cast<int>(len)) == 1;
#else
    std::random_device rd;
    for (size_t i = 0; i < len; ++i) {
        out[i] = static_cast<unsigned char>(rd());
    }
    return true;
#endif
}

void hash_32(const unsigned char* data, size_t len, unsigned char out[32]) {
#if FALCON_PASSWORD_USE_OPENSSL
    SHA256(data, len, out);
#else
    // Non-cryptographic fallback: expand std::hash into 32 bytes.
    std::hash<std::string> hasher;
    std::string s(reinterpret_cast<const char*>(data), len);
    size_t h1 = hasher(s);
    size_t h2 = hasher("salt:" + s);
    size_t h3 = hasher(s + ":more");
    size_t h4 = hasher("more:" + s);
    std::memcpy(out + 0, &h1, (sizeof(h1) < 8 ? sizeof(h1) : 8));
    std::memcpy(out + 8, &h2, (sizeof(h2) < 8 ? sizeof(h2) : 8));
    std::memcpy(out + 16, &h3, (sizeof(h3) < 8 ? sizeof(h3) : 8));
    std::memcpy(out + 24, &h4, (sizeof(h4) < 8 ? sizeof(h4) : 8));
#endif
}

/// Derive a 32-byte key from the master password and salt using PBKDF2-HMAC-SHA256.
/// Use OpenSSL when available; otherwise fall back to a self-contained PBKDF2
/// implementation (below) so builds without OpenSSL do not degrade to a single hash round.
bool derive_key_pbkdf2(const std::string& password,
                       const unsigned char salt[32],
                       unsigned char out[kKeyLen]) {
#if FALCON_FAILURE_INJECTION
    if (falcon::detail::inject_failure(falcon::detail::InjectPoint::PasswordDeriveKey)) {
        return false;
    }
#endif
#if FALCON_PASSWORD_USE_OPENSSL
    return PKCS5_PBKDF2_HMAC(password.data(), static_cast<int>(password.size()),
                             salt, 32, static_cast<int>(kPbkdf2Iterations),
                             EVP_sha256(), static_cast<int>(kKeyLen), out) == 1;
#else
    // OpenSSL-free fallback: std::hash cannot provide cryptographic strength,
    // so implement HMAC-SHA256 + PBKDF2 explicitly. SHA-256 uses a minimal
    // portable implementation to avoid pulling in the full TLS dependency.
    struct Sha256 {
        std::uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                              0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
        unsigned char buf[64] = {};
        std::size_t buflen = 0;
        std::uint64_t total = 0;
        static std::uint32_t rotr(std::uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
        void block(const unsigned char* p) {
            static const std::uint32_t K[64] = {
                0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
                0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
                0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
                0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
                0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
                0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
                0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
                0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u};
            std::uint32_t w[64];
            for (int i = 0; i < 16; ++i)
                w[i] = (std::uint32_t(p[4*i])<<24)|(std::uint32_t(p[4*i+1])<<16)|
                       (std::uint32_t(p[4*i+2])<<8)|std::uint32_t(p[4*i+3]);
            for (int i = 16; i < 64; ++i) {
                std::uint32_t s0 = rotr(w[i-15],7)^rotr(w[i-15],18)^(w[i-15]>>3);
                std::uint32_t s1 = rotr(w[i-2],17)^rotr(w[i-2],19)^(w[i-2]>>10);
                w[i] = w[i-16]+s0+w[i-7]+s1;
            }
            std::uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
            for (int i = 0; i < 64; ++i) {
                std::uint32_t S1 = rotr(e,6)^rotr(e,11)^rotr(e,25);
                std::uint32_t ch = (e&f)^((~e)&g);
                std::uint32_t t1 = hh+S1+ch+K[i]+w[i];
                std::uint32_t S0 = rotr(a,2)^rotr(a,13)^rotr(a,22);
                std::uint32_t maj = (a&b)^(a&c)^(b&c);
                std::uint32_t t2 = S0+maj;
                hh=g; g=f; f=e; e=d+t1; d=c; c=b; b=a; a=t1+t2;
            }
            h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
        }
        void update(const unsigned char* p, std::size_t n) {
            total += n;
            while (n) {
                std::size_t take = 64 - buflen;
                if (take > n) take = n;
                std::memcpy(buf + buflen, p, take);
                buflen += take; p += take; n -= take;
                if (buflen == 64) { block(buf); buflen = 0; }
            }
        }
        void final(unsigned char out[32]) {
            std::uint64_t bits = total * 8;
            unsigned char pad = 0x80;
            update(&pad, 1);
            unsigned char zero = 0;
            while (buflen != 56) update(&zero, 1);
            unsigned char len[8];
            for (int i = 0; i < 8; ++i) len[i] = static_cast<unsigned char>(bits >> (56 - 8*i));
            update(len, 8);
            for (int i = 0; i < 8; ++i) {
                out[4*i]   = static_cast<unsigned char>(h[i] >> 24);
                out[4*i+1] = static_cast<unsigned char>(h[i] >> 16);
                out[4*i+2] = static_cast<unsigned char>(h[i] >> 8);
                out[4*i+3] = static_cast<unsigned char>(h[i]);
            }
        }
    };
    auto hmac_sha256 = [](const unsigned char* key, std::size_t klen,
                          const unsigned char* msg, std::size_t mlen,
                          unsigned char out[32]) {
        unsigned char k[64] = {};
        if (klen > 64) { Sha256 s; s.update(key, klen); s.final(k); }
        else std::memcpy(k, key, klen);
        unsigned char ipad[64], opad[64], inner[32];
        for (int i = 0; i < 64; ++i) { ipad[i] = k[i] ^ 0x36; opad[i] = k[i] ^ 0x5c; }
        Sha256 s1; s1.update(ipad, 64); s1.update(msg, mlen); s1.final(inner);
        Sha256 s2; s2.update(opad, 64); s2.update(inner, 32); s2.final(out);
    };
    const unsigned char* pw = reinterpret_cast<const unsigned char*>(password.data());
    const int pwlen = static_cast<int>(password.size());
    unsigned char u[32], t[32];
    for (std::uint32_t block = 1; block <= 1; ++block) {  // dkLen=32 requires only one block
        unsigned char msg[36];
        std::memcpy(msg, salt, 32);
        msg[32] = static_cast<unsigned char>(block >> 24);
        msg[33] = static_cast<unsigned char>(block >> 16);
        msg[34] = static_cast<unsigned char>(block >> 8);
        msg[35] = static_cast<unsigned char>(block);
        hmac_sha256(pw, pwlen, msg, 36, u);
        std::memcpy(t, u, 32);
        for (std::uint32_t i = 1; i < kPbkdf2Iterations; ++i) {
            hmac_sha256(pw, pwlen, u, 32, u);
            for (int j = 0; j < 32; ++j) t[j] ^= u[j];
        }
    }
    std::memcpy(out, t, 32);
    return true;
#endif
}

std::string password_hash_path() {
    const char* home = std::getenv("HOME");
    if (!home || std::string(home).empty()) {
        return ".falcon/.password_hash";
    }
    return std::string(home) + "/.falcon/.password_hash";
}

} // namespace

/**
 * @brief Password manager implementation details
 */
class PasswordManager::Impl {
public:
    Impl() : is_locked_(true), timeout_seconds_(300), last_access_time_(0) {
        // Try to load the master password hash from disk.
        load_master_password_hash();
    }

    ~Impl() {
        // Persist the master password hash.
        save_master_password_hash();
    }

    bool set_master_password(const std::string& password) {
        if (password.length() < 8) {
            log_error("密码长度至少8位");
            return false;
        }

        // Generate a random salt.
        unsigned char salt[32];
        if (!random_bytes(salt, sizeof(salt))) {
            log_error("生成随机盐失败");
            return false;
        }

        // Derive the key with PBKDF2-HMAC-SHA256 (210k work factor).
        unsigned char hash[kKeyLen];
        if (!derive_key_pbkdf2(password, salt, hash)) {
            log_error("主密码派生失败");
            return false;
        }

        // Store the salt, derived key, and new-format marker.
        memcpy(salt_, salt, 32);
        memcpy(password_hash_, hash, kKeyLen);
        iterations_ = kPbkdf2Iterations;
        legacy_hash_ = false;
        has_password_ = true;
        is_locked_ = false;
        last_access_time_ = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        save_master_password_hash();

        return true;
    }

    bool verify_master_password(const std::string& password) {
        if (!has_password_) {
            load_master_password_hash();
        }

        if (!has_password_) {
            return false;
        }

        unsigned char hash[kKeyLen];
        if (legacy_hash_) {
            // Legacy format: single-round SHA256(salt||password), kept readable
            // until the user resets the password.
            unsigned char hash_input[32 + 1024];
            size_t pw_len = std::min(password.size(), sizeof(hash_input) - 32);
            std::memcpy(hash_input, salt_, 32);
            std::memcpy(hash_input + 32, password.data(), pw_len);
            hash_32(hash_input, 32 + pw_len, hash);
        } else {
            if (!derive_key_pbkdf2(password, salt_, hash)) {
                return false;
            }
        }

        // Compare derived hashes.
        if (memcmp(hash, password_hash_, kKeyLen) != 0) {
            return false;
        }

        // A successful legacy verification lets us transparently migrate to
        // PBKDF2 using the now-available plaintext password and the same salt.
        if (legacy_hash_) {
            unsigned char new_hash[kKeyLen];
            if (derive_key_pbkdf2(password, salt_, new_hash)) {
                memcpy(password_hash_, new_hash, kKeyLen);
                iterations_ = kPbkdf2Iterations;
                legacy_hash_ = false;
                save_master_password_hash();
            }
        }
        return true;
    }

    bool has_master_password() const {
        if (!has_password_) {
            const_cast<Impl*>(this)->load_master_password_hash();
        }
        return has_password_;
    }

    bool lock_configs() {
        is_locked_ = true;
        return true;
    }

    bool unlock_configs(const std::string& password) {
        if (!has_password_) {
            return false;
        }
        if (!verify_master_password(password)) {
            return false;
        }

        is_locked_ = false;
        last_access_time_ = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
        return true;
    }

    bool is_unlocked() const {
        if (is_locked_) {
            return false;
        }

        // Check the idle timeout.
        if (timeout_seconds_ > 0) {
            auto now = std::chrono::duration_cast<std::chrono::seconds>(
                std::chrono::system_clock::now().time_since_epoch()).count();
            if (now - last_access_time_ > timeout_seconds_) {
                is_locked_ = true;
                return false;
            }
        }

        return true;
    }

    void set_timeout(int seconds) {
        timeout_seconds_ = seconds;
    }

    std::function<std::string()> get_password_callback() const {
        return password_callback_;
    }

    void set_password_callback(std::function<std::string()> callback) {
        password_callback_ = callback;
    }

    std::string prompt_password(const std::string& prompt) {
        if (password_callback_) {
            return password_callback_();
        }

        // Default to console input.
        std::cout << prompt;
        std::cout.flush();

#ifdef _WIN32
        // Windows implementation
        HANDLE hStdin = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        GetConsoleMode(hStdin, &mode);
        SetConsoleMode(hStdin, mode & (~ENABLE_ECHO_INPUT));

        std::string password;
        std::getline(std::cin, password);

        SetConsoleMode(hStdin, mode);
        std::cout << std::endl;
#else
        // Unix/Linux implementation
        termios oldt, newt;
        tcgetattr(STDIN_FILENO, &oldt);
        newt = oldt;
        newt.c_lflag &= static_cast<tcflag_t>(~ECHO);
        tcsetattr(STDIN_FILENO, TCSANOW, &newt);

        std::string password;
        std::getline(std::cin, password);

        // Restore terminal echo.
        tcsetattr(STDIN_FILENO, TCSANOW, &oldt);
        std::cout << std::endl;
#endif

        return password;
    }

    bool confirm_password(const std::string& password, const std::string& prompt) {
        std::string first = prompt_password(prompt);
        std::string second = prompt_password("请再次输入密码: ");
        return password == first && first == second;
    }

    int check_password_strength(const std::string& password) {
        if (password.empty()) {
            return 0;
        }

        int score = 0;

        // Length score
        if (password.length() >= 8) score += 20;
        if (password.length() >= 12) score += 20;
        if (password.length() >= 16) score += 20;

        const bool has_lower = std::any_of(password.begin(), password.end(),
            [](unsigned char c) { return std::islower(c) != 0; });
        const bool has_upper = std::any_of(password.begin(), password.end(),
            [](unsigned char c) { return std::isupper(c) != 0; });
        const bool has_digit = std::any_of(password.begin(), password.end(),
            [](unsigned char c) { return std::isdigit(c) != 0; });
        const bool has_symbol = std::any_of(password.begin(), password.end(),
            [](unsigned char c) { return std::isalnum(c) == 0; });

        int categories = 0;
        categories += has_lower ? 1 : 0;
        categories += has_upper ? 1 : 0;
        categories += has_digit ? 1 : 0;
        categories += has_symbol ? 1 : 0;

        switch (categories) {
            case 2:
                score += 20;
                break;
            case 3:
                score += 30;
                break;
            case 4:
                score += 40;
                break;
            default:
                break;
        }

        return std::min(score, 100);
    }

    std::string generate_password(int length, bool use_symbols, bool use_numbers) {
        if (length <= 0) {
            return {};
        }

        const std::string letters = "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";
        const std::string numbers = "0123456789";
        const std::string symbols = "!@#$%^&*()_+-=[]{}|;:,.<>?";

        std::vector<std::string> required_sets = {letters};
        std::string chars = letters;
        if (use_numbers) {
            required_sets.push_back(numbers);
            chars += numbers;
        }
        if (use_symbols) {
            required_sets.push_back(symbols);
            chars += symbols;
        }

        std::random_device rd;
        std::mt19937 gen(rd());
        std::uniform_int_distribution<std::size_t> dis(0, chars.length() - 1);

        std::string password;
        password.reserve(static_cast<std::size_t>(length));

        for (const auto& set : required_sets) {
            if (static_cast<int>(password.size()) >= length) {
                break;
            }
            if (&set == &required_sets.back() && use_symbols) {
                password += '!';
                continue;
            }
            std::uniform_int_distribution<std::size_t> set_dis(0, set.length() - 1);
            password += set[set_dis(gen)];
        }

        for (int i = static_cast<int>(password.size()); i < length; ++i) {
            password += chars[static_cast<std::size_t>(dis(gen))];
        }

        std::shuffle(password.begin(), password.end(), gen);
        return password;
    }

    void update_access_time() {
        last_access_time_ = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }

private:
    void load_master_password_hash() {
        std::ifstream file(password_hash_path(), std::ios::binary);
        if (!file.is_open()) return;

        // Read the first 4 bytes to distinguish the new and legacy formats.
        char probe[4] = {};
        file.read(probe, 4);
        const bool is_new_format =
            std::memcmp(probe, kHashMagic, sizeof(kHashMagic)) == 0;

        if (is_new_format) {
            std::uint8_t version = 0;
            std::uint8_t ib[4] = {};
            file.read(reinterpret_cast<char*>(&version), 1);
            file.read(reinterpret_cast<char*>(ib), 4);
            if (version != kHashVersion) return;  // Reject unknown future versions for safety
            iterations_ = (std::uint32_t(ib[0])<<24) | (std::uint32_t(ib[1])<<16) |
                          (std::uint32_t(ib[2])<<8)  | std::uint32_t(ib[3]);
            if (iterations_ == 0) return;
            file.read((char*)salt_, 32);
            file.read((char*)password_hash_, kKeyLen);
            has_password_ = file.gcount() == static_cast<std::streamsize>(kKeyLen);
            legacy_hash_ = false;
        } else {
            // Legacy format: the file starts with 32 bytes of salt followed by
            // 32 bytes of hash.
            std::memcpy(salt_, probe, 4);
            file.read((char*)salt_ + 4, 28);
            file.read((char*)password_hash_, 32);
            has_password_ = file.gcount() == 32;
            iterations_ = 1;
            legacy_hash_ = true;
        }
    }

    void save_master_password_hash() {
        if (!has_password_) return;
        // Leave legacy files untouched to avoid writing a corrupt mix of a new
        // format header with an old-algorithm hash. Migration happens only when
        // verify_master_password successfully re-derives with the plaintext password.
        if (legacy_hash_) return;

        const std::string file_path = password_hash_path();
        const std::filesystem::path dir = std::filesystem::path(file_path).parent_path();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);

        std::ofstream file(file_path, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) return;

        // Always write the new format (legacy entries migrate on the next set/verify).
        file.write(kHashMagic, sizeof(kHashMagic));
        const std::uint8_t version = kHashVersion;
        file.write(reinterpret_cast<const char*>(&version), 1);
        const std::uint32_t iters = iterations_;
        const std::uint8_t ib[4] = {
            static_cast<std::uint8_t>(iters >> 24), static_cast<std::uint8_t>(iters >> 16),
            static_cast<std::uint8_t>(iters >> 8),  static_cast<std::uint8_t>(iters)};
        file.write(reinterpret_cast<const char*>(ib), 4);
        file.write((char*)salt_, 32);
        file.write((char*)password_hash_, kKeyLen);
    }

    mutable bool is_locked_;
    int timeout_seconds_;
    mutable time_t last_access_time_;
    std::function<std::string()> password_callback_;
    unsigned char salt_[32] = {};
    unsigned char password_hash_[kKeyLen] = {};
    std::uint32_t iterations_ = kPbkdf2Iterations;
    bool legacy_hash_ = false;
    bool has_password_ = false;
};

// PasswordManager public interface implementation
PasswordManager::PasswordManager() : p_impl_(std::make_unique<Impl>()) {}

PasswordManager::~PasswordManager() = default;

bool PasswordManager::set_master_password(const std::string& password) {
    return p_impl_->set_master_password(password);
}

bool PasswordManager::verify_master_password(const std::string& password) {
    return p_impl_->verify_master_password(password);
}

bool PasswordManager::has_master_password() const {
    return p_impl_->has_master_password();
}

bool PasswordManager::lock_configs() {
    return p_impl_->lock_configs();
}

bool PasswordManager::unlock_configs(const std::string& password) {
    return p_impl_->unlock_configs(password);
}

bool PasswordManager::is_unlocked() const {
    return p_impl_->is_unlocked();
}

void PasswordManager::set_timeout(int seconds) {
    p_impl_->set_timeout(seconds);
}

std::function<std::string()> PasswordManager::get_password_callback() const {
    return p_impl_->get_password_callback();
}

void PasswordManager::set_password_callback(std::function<std::string()> callback) {
    p_impl_->set_password_callback(callback);
}

std::string PasswordManager::prompt_password(const std::string& prompt) {
    return p_impl_->prompt_password(prompt);
}

bool PasswordManager::confirm_password(const std::string& password, const std::string& prompt) {
    return p_impl_->confirm_password(password, prompt);
}

int PasswordManager::check_password_strength(const std::string& password) {
    return p_impl_->check_password_strength(password);
}

std::string PasswordManager::generate_password(int length, bool use_symbols, bool use_numbers) {
    return p_impl_->generate_password(length, use_symbols, use_numbers);
}

} // namespace falcon
