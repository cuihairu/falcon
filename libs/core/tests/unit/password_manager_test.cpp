// Falcon Password Manager Unit Tests

#include <falcon/password_manager.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#if __has_include(<openssl/sha.h>)
#include <openssl/sha.h>
#define FALCON_TEST_HAS_OPENSSL_SHA 1
#endif

#if FALCON_FAILURE_INJECTION
#include <falcon/detail/injection.hpp>
#endif

#if defined(_WIN32)
#include <direct.h>
#else
#include <unistd.h>
#endif

namespace {

class ScopedEnvVar {
public:
    ScopedEnvVar(const char* name, const std::string& value)
        : name_(name) {
        const char* old = std::getenv(name);
        if (old) {
            had_old_ = true;
            old_ = old;
        }
        set(value);
    }

    ~ScopedEnvVar() {
        if (had_old_) {
            set(old_);
        } else {
            unset();
        }
    }

    ScopedEnvVar(const ScopedEnvVar&) = delete;
    ScopedEnvVar& operator=(const ScopedEnvVar&) = delete;

private:
    void set(const std::string& value) {
#if defined(_WIN32)
        _putenv_s(name_.c_str(), value.c_str());
#else
        setenv(name_.c_str(), value.c_str(), 1);
#endif
    }

    void unset() {
#if defined(_WIN32)
        _putenv_s(name_.c_str(), "");
#else
        unsetenv(name_.c_str());
#endif
    }

    std::string name_;
    bool had_old_ = false;
    std::string old_;
};

std::filesystem::path unique_temp_dir(const std::string& prefix) {
    auto base = std::filesystem::temp_directory_path();
    auto dir = base / (prefix + std::to_string(static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count())));
    std::filesystem::create_directories(dir);
    return dir;
}

} // namespace

TEST(PasswordManagerTest, SetVerifyLockUnlock) {
    auto home = unique_temp_dir("falcon_pw_home_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_FALSE(pm.has_master_password());
    EXPECT_FALSE(pm.verify_master_password("anything"));

    EXPECT_FALSE(pm.set_master_password("short"));
    EXPECT_TRUE(pm.set_master_password("GoodPass1!"));
    EXPECT_TRUE(pm.has_master_password());

    EXPECT_TRUE(pm.verify_master_password("GoodPass1!"));
    EXPECT_FALSE(pm.verify_master_password("WrongPass1!"));

    EXPECT_TRUE(pm.lock_configs());
    EXPECT_FALSE(pm.is_unlocked());

    EXPECT_FALSE(pm.unlock_configs("WrongPass1!"));
    EXPECT_TRUE(pm.unlock_configs("GoodPass1!"));
    EXPECT_TRUE(pm.is_unlocked());
}

TEST(PasswordManagerTest, StrengthAndGeneration) {
    falcon::PasswordManager pm;

    EXPECT_LT(pm.check_password_strength("abcdefg"), 40);
    EXPECT_GT(pm.check_password_strength("Abcdef12!"), 40);

    auto alpha_only = pm.generate_password(32, false, false);
    ASSERT_EQ(alpha_only.size(), 32u);
    for (char c : alpha_only) {
        EXPECT_TRUE(std::isalpha(static_cast<unsigned char>(c)));
    }

    auto with_numbers = pm.generate_password(32, false, true);
    ASSERT_EQ(with_numbers.size(), 32u);
    for (char c : with_numbers) {
        EXPECT_TRUE(std::isalnum(static_cast<unsigned char>(c)));
    }
}

TEST(PasswordManagerTest, PersistsToHomeDirectory) {
    auto home = unique_temp_dir("falcon_pw_home_persist_");
    ScopedEnvVar scoped_home("HOME", home.string());

    {
        falcon::PasswordManager pm;
        EXPECT_TRUE(pm.set_master_password("GoodPass1!"));
    }

    falcon::PasswordManager pm2;
    EXPECT_TRUE(pm2.has_master_password());
    EXPECT_TRUE(pm2.verify_master_password("GoodPass1!"));
    EXPECT_FALSE(pm2.verify_master_password("WrongPass1!"));
}

//==============================================================================
// Password strength tests
//==============================================================================

TEST(PasswordStrengthTest, EmptyPassword) {
    falcon::PasswordManager pm;
    EXPECT_EQ(pm.check_password_strength(""), 0);
}

TEST(PasswordStrengthTest, VeryShortPassword) {
    falcon::PasswordManager pm;
    EXPECT_LT(pm.check_password_strength("a"), 20);
    EXPECT_LT(pm.check_password_strength("abc"), 20);
}

TEST(PasswordStrengthTest, Exactly8Chars) {
    falcon::PasswordManager pm;
    EXPECT_GE(pm.check_password_strength("abcdefgh"), 20);
}

TEST(PasswordStrengthTest, OnlyLowercase) {
    falcon::PasswordManager pm;
    EXPECT_LT(pm.check_password_strength("abcdefgh"), 30);
}

TEST(PasswordStrengthTest, OnlyUppercase) {
    falcon::PasswordManager pm;
    EXPECT_LT(pm.check_password_strength("ABCDEFGH"), 30);
}

TEST(PasswordStrengthTest, OnlyNumbers) {
    falcon::PasswordManager pm;
    EXPECT_LT(pm.check_password_strength("12345678"), 30);
}

TEST(PasswordStrengthTest, MixedLowerUpper) {
    falcon::PasswordManager pm;
    EXPECT_GE(pm.check_password_strength("Abcdefgh"), 40);
}

TEST(PasswordStrengthTest, MixedWithNumbers) {
    falcon::PasswordManager pm;
    EXPECT_GE(pm.check_password_strength("Abcdef12"), 50);
}

TEST(PasswordStrengthTest, FullComplex) {
    falcon::PasswordManager pm;
    EXPECT_EQ(pm.check_password_strength("Abcdef12!"), 60);
}

TEST(PasswordStrengthTest, LongComplexPassword) {
    falcon::PasswordManager pm;
    EXPECT_EQ(pm.check_password_strength("Abcdef12!Ghijklm34@"), 100);
}

TEST(PasswordStrengthTest, VeryLongPassword) {
    falcon::PasswordManager pm;
    std::string very_long(100, 'A');
    very_long += "1a!";
    EXPECT_EQ(pm.check_password_strength(very_long), 100);
}

//==============================================================================
// Password generation tests
//==============================================================================

TEST(PasswordGenerationTest, DefaultLength) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password();
    EXPECT_EQ(password.size(), 16u);
    EXPECT_NE(password.find("!"), std::string::npos);
}

TEST(PasswordGenerationTest, CustomLength) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(8);
    EXPECT_EQ(password.size(), 8u);
}

TEST(PasswordGenerationTest, VeryLongPassword) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(256);
    EXPECT_EQ(password.size(), 256u);
}

TEST(PasswordGenerationTest, ZeroLength) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(0);
    EXPECT_EQ(password.size(), 0u);
}

TEST(PasswordGenerationTest, AlphaOnly) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(32, false, false);
    EXPECT_EQ(password.size(), 32u);
    for (char c : password) {
        EXPECT_TRUE(std::isalpha(static_cast<unsigned char>(c)));
    }
}

TEST(PasswordGenerationTest, AlphaAndNumbers) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(32, false, true);
    EXPECT_EQ(password.size(), 32u);
    bool has_alpha = false;
    bool has_digit = false;
    for (char c : password) {
        if (std::isalpha(static_cast<unsigned char>(c))) has_alpha = true;
        if (std::isdigit(static_cast<unsigned char>(c))) has_digit = true;
        EXPECT_TRUE(std::isalnum(static_cast<unsigned char>(c)));
    }
    EXPECT_TRUE(has_alpha);
    EXPECT_TRUE(has_digit);
}

TEST(PasswordGenerationTest, AlphaAndSymbols) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(32, true, false);
    EXPECT_EQ(password.size(), 32u);
    bool has_alpha = false;
    bool has_symbol = false;
    for (char c : password) {
        if (std::isalpha(static_cast<unsigned char>(c))) has_alpha = true;
        if (!std::isalnum(static_cast<unsigned char>(c))) has_symbol = true;
    }
    EXPECT_TRUE(has_alpha);
    EXPECT_TRUE(has_symbol);
}

TEST(PasswordGenerationTest, AllCharTypes) {
    falcon::PasswordManager pm;
    auto password = pm.generate_password(64, true, true);
    EXPECT_EQ(password.size(), 64u);
}

//==============================================================================
// Password callback tests
//==============================================================================

TEST(PasswordCallbackTest, SetAndGetCallback) {
    falcon::PasswordManager pm;

    bool callback_called = false;
    std::string test_password = "TestPass123!";

    pm.set_password_callback([&]() {
        callback_called = true;
        return test_password;
    });

    auto callback = pm.get_password_callback();
    ASSERT_TRUE(callback);

    std::string result = callback();
    EXPECT_TRUE(callback_called);
    EXPECT_EQ(result, test_password);
}

TEST(PasswordCallbackTest, PromptWithCallback) {
    falcon::PasswordManager pm;

    std::string test_password = "CallbackPass123!";
    pm.set_password_callback([&]() { return test_password; });

    std::string result = pm.prompt_password("Enter password: ");
    EXPECT_EQ(result, test_password);
}

TEST(PasswordCallbackTest, ConfirmWithCallback) {
    falcon::PasswordManager pm;

    int call_count = 0;
    pm.set_password_callback([&]() {
        call_count++;
        return (call_count == 1) ? "Password123!" : "Password123!";
    });

    bool confirmed = pm.confirm_password("Password123!");
    EXPECT_TRUE(confirmed);
    EXPECT_EQ(call_count, 2);
}

TEST(PasswordCallbackTest, ConfirmWithMismatch) {
    falcon::PasswordManager pm;

    int call_count = 0;
    pm.set_password_callback([&]() {
        call_count++;
        return (call_count == 1) ? "Password123!" : "Different456!";
    });

    bool confirmed = pm.confirm_password("Password123!");
    EXPECT_FALSE(confirmed);
    EXPECT_EQ(call_count, 2);
}

//==============================================================================
// Timeout tests
//==============================================================================

TEST(PasswordTimeoutTest, SetTimeout) {
    falcon::PasswordManager pm;

    pm.set_timeout(60);
    // Setting the timeout never fails; this only verifies the API
}

TEST(PasswordTimeoutTest, TimeoutZeroNeverExpires) {
    auto home = unique_temp_dir("falcon_pw_home_timeout_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_TRUE(pm.set_master_password("GoodPass1!"));

    pm.set_timeout(0);  // Never expires

    EXPECT_TRUE(pm.is_unlocked());

    // Wait briefly
    std::this_thread::sleep_for(std::chrono::milliseconds(100));

    // Should remain unlocked
    EXPECT_TRUE(pm.is_unlocked());
}

TEST(PasswordTimeoutTest, ShortTimeout) {
    auto home = unique_temp_dir("falcon_pw_home_short_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_TRUE(pm.set_master_password("GoodPass1!"));

    pm.set_timeout(1);  // 1-second timeout

    EXPECT_TRUE(pm.is_unlocked());

    // Wait longer than the timeout
    std::this_thread::sleep_for(std::chrono::seconds(2));

    // Should auto-lock
    EXPECT_FALSE(pm.is_unlocked());
}

//==============================================================================
// Boundary condition tests
//==============================================================================

TEST(PasswordBoundary, SetPasswordExactly8Chars) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_TRUE(pm.set_master_password("12345678"));
    EXPECT_TRUE(pm.has_master_password());
}

TEST(PasswordBoundary, SetPassword7Chars) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_FALSE(pm.set_master_password("1234567"));
}

TEST(PasswordBoundary, SetPasswordVeryLong) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    std::string very_long(2000, 'A');
    very_long += "1!";  // Ensure the strength requirements are met

    EXPECT_TRUE(pm.set_master_password(very_long));
    EXPECT_TRUE(pm.verify_master_password(very_long));
}

TEST(PasswordBoundary, VerifyWithoutSetPassword) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_FALSE(pm.verify_master_password("anything"));
}

TEST(PasswordBoundary, LockWithoutPassword) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_TRUE(pm.lock_configs());
    EXPECT_FALSE(pm.is_unlocked());
}

TEST(PasswordBoundary, UnlockWithoutPassword) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_FALSE(pm.unlock_configs("anypassword"));
}

TEST(PasswordBoundary, MultipleLockUnlock) {
    auto home = unique_temp_dir("falcon_pw_boundary_");
    ScopedEnvVar scoped_home("HOME", home.string());

    falcon::PasswordManager pm;
    EXPECT_TRUE(pm.set_master_password("GoodPass1!"));

    for (int i = 0; i < 5; ++i) {
        EXPECT_TRUE(pm.lock_configs());
        EXPECT_FALSE(pm.is_unlocked());
        EXPECT_TRUE(pm.unlock_configs("GoodPass1!"));
        EXPECT_TRUE(pm.is_unlocked());
    }
}

//==============================================================================
// Special character tests
//==============================================================================

TEST(PasswordSpecial, UnicodeCharacters) {
    falcon::PasswordManager pm;

    // Unicode password
    std::string unicode_pass = "Password123!中文";
    int strength = pm.check_password_strength(unicode_pass);
    EXPECT_GT(strength, 0);
}

TEST(PasswordSpecial, AllSpecialCharacters) {
    falcon::PasswordManager pm;

    std::string special_only = "!@#$%^&*()_+-=[]{}|;:,.<>?";
    int strength = pm.check_password_strength(special_only);
    EXPECT_GT(strength, 0);
}

TEST(PasswordSpecial, SpacesInPassword) {
    falcon::PasswordManager pm;

    std::string with_spaces = "Pass word 123!";
    int strength = pm.check_password_strength(with_spaces);
    EXPECT_GE(strength, 50);
}

//==============================================================================
// Concurrency tests
//==============================================================================

TEST(PasswordConcurrency, MultipleManagers) {
    auto home = unique_temp_dir("falcon_pw_concur_");
    ScopedEnvVar scoped_home("HOME", home.string());

    {
        falcon::PasswordManager pm1;
        falcon::PasswordManager pm2;

        EXPECT_TRUE(pm1.set_master_password("GoodPass1!"));
        EXPECT_TRUE(pm1.has_master_password());

        // pm2 should see the same password
        EXPECT_TRUE(pm2.has_master_password());
        EXPECT_TRUE(pm2.verify_master_password("GoodPass1!"));
    }
}

//==============================================================================
// Password persistence tests
//==============================================================================

TEST(PasswordPersistence, LoadExistingHash) {
    auto home = unique_temp_dir("falcon_pw_load_");
    ScopedEnvVar scoped_home("HOME", home.string());

    // Create a password manager and set the master password
    {
        falcon::PasswordManager pm;
        EXPECT_TRUE(pm.set_master_password("PersistPass1!"));
    }

    // A new instance should load the password
    falcon::PasswordManager pm2;
    EXPECT_TRUE(pm2.has_master_password());
    EXPECT_TRUE(pm2.verify_master_password("PersistPass1!"));
    EXPECT_FALSE(pm2.verify_master_password("WrongPass!"));
}

#if FALCON_FAILURE_INJECTION
TEST(PasswordManagerInjectionTest, SaltAndDerivationFailuresAreReported) {
    auto home = unique_temp_dir("falcon_pw_inject_");
    ScopedEnvVar scoped_home("HOME", home.string());
    using falcon::detail::InjectPoint;
    using falcon::detail::ScopedInjection;

    {
        ScopedInjection injection(InjectPoint::PasswordRandomSalt);
        falcon::PasswordManager pm;
        EXPECT_FALSE(pm.set_master_password("InjectedSalt123!"));
    }
    {
        ScopedInjection injection(InjectPoint::PasswordDeriveKey);
        falcon::PasswordManager pm;
        EXPECT_FALSE(pm.set_master_password("InjectedDerive123!"));
    }
    falcon::PasswordManager pm;
    EXPECT_TRUE(pm.set_master_password("HealthyPass123!"));
    EXPECT_TRUE(pm.verify_master_password("HealthyPass123!"));
}
#endif

TEST(PasswordPersistence, LegacyHashIsVerifiedAndMigratedToPbkdf2) {
#if defined(FALCON_TEST_HAS_OPENSSL_SHA)
    auto home = unique_temp_dir("falcon_pw_legacy_");
    ScopedEnvVar scoped_home("HOME", home.string());
    const auto hash_path = home / ".falcon" / ".password_hash";
    ASSERT_TRUE(std::filesystem::create_directories(hash_path.parent_path()));

    const std::string password = "LegacyPass123!";
    const std::vector<unsigned char> salt(32, 0x5A);
    std::vector<unsigned char> input(salt.begin(), salt.end());
    input.insert(input.end(), password.begin(), password.end());
    unsigned char digest[SHA256_DIGEST_LENGTH] = {};
    SHA256(input.data(), input.size(), digest);

    {
        std::ofstream out(hash_path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(salt.data()),
                  static_cast<std::streamsize>(salt.size()));
        out.write(reinterpret_cast<const char*>(digest), SHA256_DIGEST_LENGTH);
    }

    falcon::PasswordManager pm;
    ASSERT_TRUE(pm.has_master_password());
    EXPECT_TRUE(pm.verify_master_password(password));
    EXPECT_FALSE(pm.verify_master_password("WrongLegacyPass!"));

    std::ifstream migrated(hash_path, std::ios::binary);
    char magic[4] = {};
    migrated.read(magic, sizeof(magic));
    EXPECT_EQ(std::string(magic, sizeof(magic)), "FPW2");

    falcon::PasswordManager pm2;
    EXPECT_TRUE(pm2.verify_master_password(password));
#else
    GTEST_SKIP() << "OpenSSL SHA-256 is required to synthesize a legacy hash";
#endif
}

TEST(PasswordPersistence, ChangePassword) {
    auto home = unique_temp_dir("falcon_pw_change_");
    ScopedEnvVar scoped_home("HOME", home.string());

    {
        falcon::PasswordManager pm;
        EXPECT_TRUE(pm.set_master_password("OldPass123!"));
        EXPECT_TRUE(pm.verify_master_password("OldPass123!"));

        // Change the password
        EXPECT_TRUE(pm.set_master_password("NewPass456!"));
        EXPECT_TRUE(pm.verify_master_password("NewPass456!"));
        EXPECT_FALSE(pm.verify_master_password("OldPass123!"));
    }

    // A new instance should use the new password
    falcon::PasswordManager pm2;
    EXPECT_TRUE(pm2.verify_master_password("NewPass456!"));
    EXPECT_FALSE(pm2.verify_master_password("OldPass123!"));
}

//==============================================================================
// Generated password uniqueness test
//==============================================================================

TEST(PasswordGenerationUniqueness, DifferentPasswords) {
    falcon::PasswordManager pm;

    std::vector<std::string> passwords;
    for (int i = 0; i < 10; ++i) {
        passwords.push_back(pm.generate_password(16));
    }

    // All generated passwords should differ (tiny chance of collision)
    std::set<std::string> unique(passwords.begin(), passwords.end());
    EXPECT_EQ(unique.size(), 10u);
}

TEST(PasswordGenerationUniqueness, UniqueWithDifferentParams) {
    falcon::PasswordManager pm;

    auto p1 = pm.generate_password(16, true, true);
    auto p2 = pm.generate_password(16, false, false);
    auto p3 = pm.generate_password(16, false, true);

    // Different parameters should produce different passwords
    EXPECT_NE(p1, p2);
    EXPECT_NE(p2, p3);
}

//==============================================================================
// Batch S: HOME fallback / console branch / very short generation
//==============================================================================

/// Temporarily switch the process working directory (restored on destruction);
/// if construction fails (current_path/chdir error), ok() is false and destruction is a no-op
class ScopedChdir {
public:
    explicit ScopedChdir(const std::filesystem::path& dir) {
        std::error_code ec;
        old_ = std::filesystem::current_path(ec);
        if (ec) {
            return;
        }
#if defined(_WIN32)
        ok_ = ::_chdir(dir.string().c_str()) == 0;
#else
        ok_ = ::chdir(dir.string().c_str()) == 0;
#endif
    }

    ~ScopedChdir() {
        if (ok_) {
#if defined(_WIN32)
            ::_chdir(old_.string().c_str());
#else
            ::chdir(old_.string().c_str());
#endif
        }
    }

    ScopedChdir(const ScopedChdir&) = delete;
    ScopedChdir& operator=(const ScopedChdir&) = delete;

    bool ok() const { return ok_; }

private:
    std::filesystem::path old_;
    bool ok_ = false;
};

// password_hash_path returns the relative path ".falcon/.password_hash" when HOME is empty
// -- the hash file lands in the current working directory
TEST(PasswordManagerFallback, HashFallsBackToCwdWhenHomeEmpty) {
    auto sandbox = unique_temp_dir("falcon_pw_cwd_");
    ScopedEnvVar scoped_home("HOME", "");
    ScopedChdir chdir_guard(sandbox);
    ASSERT_TRUE(chdir_guard.ok());

    {
        falcon::PasswordManager pm;
        EXPECT_TRUE(pm.set_master_password("GoodPass1!"));
    }

    EXPECT_TRUE(std::filesystem::exists(sandbox / ".falcon" / ".password_hash"));

    std::error_code ec;
    std::filesystem::remove_all(sandbox, ec);
}

// With no callback, the console branch runs: tcgetattr/tcsetattr failures on a
// non-tty are ignored, and getline reads the redirected cin buffer (POSIX termios branch)
TEST(PasswordManagerFallback, PromptWithoutCallbackReadsStdin) {
    falcon::PasswordManager pm;

    std::istringstream input("typed-secret\n");
    std::streambuf* old_buf = std::cin.rdbuf(input.rdbuf());
    const std::string result = pm.prompt_password("Enter: ");
    std::cin.rdbuf(old_buf);

    EXPECT_EQ(result, "typed-secret");
}

// With length=1, the second required_sets iteration hits the "length reached" break
TEST(PasswordManagerFallback, LengthOneStopsFillingRequiredSets) {
    falcon::PasswordManager pm;

    const auto password = pm.generate_password(1, false, true);

    ASSERT_EQ(password.size(), 1u);
    EXPECT_TRUE(std::isalpha(static_cast<unsigned char>(password[0])));
}

//==============================================================================
// Main function
//==============================================================================
