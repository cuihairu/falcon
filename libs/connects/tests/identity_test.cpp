// DLC-071：设备身份与设备目录回归。
// 验收：同硬件两个独立配置生成不同密钥；重启复用本机身份；devices 仅内部模块。
#include <falcon/connects/identity.hpp>

// 内部模块通过 PRIVATE include 路径访问，不进入公共头安装树。
#include <devices/device_directory.hpp>

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace connects = falcon::connects;
namespace detail = falcon::connects::detail;

namespace {

std::string temp_dir(const std::string& name) {
    return (std::filesystem::temp_directory_path() / ("falcon_connects_" + name)).string();
}

void remove_all(const std::string& path) {
    std::error_code ec;
    std::filesystem::remove_all(path, ec);
}

}  // namespace

TEST(ConnectsIdentityTest, TwoConfigsOnSameHostGetDifferentKeys) {
    const std::string dir = temp_dir("two_configs");
    remove_all(dir);
    const std::string a = dir + "/config-a/identity.txt";
    const std::string b = dir + "/config-b/identity.txt";

    connects::IdentityLoadResult ra, rb;
    ASSERT_TRUE(connects::load_or_create_identity(a, ra)) << ra.note;
    ASSERT_TRUE(connects::load_or_create_identity(b, rb)) << rb.note;
    EXPECT_TRUE(ra.created);
    EXPECT_TRUE(rb.created);
    EXPECT_NE(ra.identity.secret_key, rb.identity.secret_key)
        << "同硬件的两个独立配置必须生成不同密钥";
    EXPECT_NE(ra.identity.public_key, rb.identity.public_key);
    remove_all(dir);
}

TEST(ConnectsIdentityTest, RestartReusesPersistedIdentity) {
    const std::string dir = temp_dir("restart");
    remove_all(dir);
    const std::string path = dir + "/identity.txt";

    connects::IdentityLoadResult first;
    ASSERT_TRUE(connects::load_or_create_identity(path, first)) << first.note;
    EXPECT_TRUE(first.created);

    connects::IdentityLoadResult second;
    ASSERT_TRUE(connects::load_or_create_identity(path, second)) << second.note;
    EXPECT_FALSE(second.created);
    EXPECT_FALSE(second.rotated);
    EXPECT_EQ(first.identity.secret_key, second.identity.secret_key)
        << "重启必须复用同一身份";
    EXPECT_EQ(first.identity.public_key, second.identity.public_key);
    remove_all(dir);
}

TEST(ConnectsIdentityTest, CorruptFileRotatesIdentity) {
    const std::string dir = temp_dir("corrupt");
    remove_all(dir);
    const std::string path = dir + "/identity.txt";
    {
        connects::IdentityLoadResult r;
        ASSERT_TRUE(connects::load_or_create_identity(path, r)) << r.note;
    }
    // 篡改种子但保留原公钥 → 持有证明失败 → 轮换。
    {
        std::ifstream in(path);
        std::string text((std::istreambuf_iterator<char>(in)),
                         std::istreambuf_iterator<char>());
        std::ofstream out(path, std::ios::trunc);
        out << "version=1\npublic_key=" << std::string(64, '0') << "\n";
        out << "secret_key=" << std::string(64, '1') << "\n";
    }
    connects::IdentityLoadResult rotated;
    ASSERT_TRUE(connects::load_or_create_identity(path, rotated)) << rotated.note;
    EXPECT_TRUE(rotated.rotated);
    remove_all(dir);
}

TEST(ConnectsIdentityTest, SignAndVerifyRoundTrip) {
    const std::string dir = temp_dir("sign_verify");
    remove_all(dir);
    connects::IdentityLoadResult loaded;
    ASSERT_TRUE(connects::load_or_create_identity(dir + "/identity.txt", loaded)) << loaded.note;
    const auto& id = loaded.identity;
    const std::string message = "falcon connects identity test";
    std::array<std::uint8_t, connects::kIdentitySignatureBytes> sig{};
    ASSERT_TRUE(connects::identity_sign(
        id, reinterpret_cast<const std::uint8_t*>(message.data()), message.size(), sig));
    EXPECT_TRUE(connects::identity_verify(
        id.public_key, reinterpret_cast<const std::uint8_t*>(message.data()), message.size(), sig));

    // 改动消息后验签失败。
    const std::string tampered = "falcon connects identity TEXT";
    EXPECT_FALSE(connects::identity_verify(
        id.public_key, reinterpret_cast<const std::uint8_t*>(tampered.data()), tampered.size(), sig));
    remove_all(dir);
}

TEST(ConnectsDevicesTest, DirectoryDeduplicatesAndDoesNotAutoTrust) {
    detail::DeviceDirectory dir;
    std::array<std::uint8_t, connects::kIdentityKeyBytes> key{};
    key.fill(0x42);
    EXPECT_TRUE(dir.add(key, "peer-a"));
    EXPECT_FALSE(dir.add(key, "peer-a-again"));  // 去重
    EXPECT_EQ(dir.size(), 1u);
    const auto* rec = dir.find(key);
    ASSERT_NE(rec, nullptr);
    EXPECT_FALSE(rec->trusted);  // 发现不自动建立信任
    EXPECT_TRUE(dir.trust(key));
    EXPECT_TRUE(dir.find(key)->trusted);
    EXPECT_TRUE(dir.remove(key));
    EXPECT_EQ(dir.find(key), nullptr);
}

TEST(ConnectsIdentityTest, UppercaseHexAndUnwritablePathsAreHandled) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("falcon_connects_identity_edges_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);

    // Uppercase hex digits are accepted when loading an existing identity.
    connects::IdentityLoadResult original;
    const auto key_path = (dir / "identity.key").string();
    ASSERT_TRUE(connects::load_or_create_identity(key_path, original));
    std::ifstream in(key_path);
    std::string text((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    in.close();
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (text[i] == '=') {
            for (std::size_t j = i + 1; j < text.size() && text[j] != '\n'; ++j) {
                if (text[j] >= 'a' && text[j] <= 'f') {
                    text[j] = static_cast<char>(text[j] - 'a' + 'A');
                }
            }
        }
    }
    std::ofstream out(key_path, std::ios::binary | std::ios::trunc);
    ASSERT_TRUE(out.good());
    out << text;
    out.close();
    connects::IdentityLoadResult upper;
    EXPECT_TRUE(connects::load_or_create_identity(key_path, upper));
    EXPECT_EQ(upper.note, "loaded existing identity") << text;
    EXPECT_EQ(upper.identity.public_key, original.identity.public_key);
    EXPECT_EQ(upper.identity.secret_key, original.identity.secret_key);

    // An empty path yields an in-memory identity without persisting.
    connects::IdentityLoadResult in_memory;
    EXPECT_FALSE(connects::load_or_create_identity("", in_memory));
    EXPECT_EQ(in_memory.note, "empty path: in-memory only");

    // A regular file as parent prevents persisting a newly generated identity.
    const auto blocking = dir / "blocking-file";
    {
        std::ofstream blocker(blocking);
        blocker << "x";
    }
    connects::IdentityLoadResult unpersisted;
    EXPECT_FALSE(connects::load_or_create_identity(
        (blocking / "nested" / "identity.key").string(), unpersisted));
    EXPECT_EQ(unpersisted.note, "persist failed: in-memory only");
}

TEST(ConnectsIdentityTest, InvalidHexAndUninspectablePathsAreHandled) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("falcon_connects_identity_hex_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);

    const auto corrupt = dir / "corrupt.key";
    {
        std::ofstream out(corrupt, std::ios::binary | std::ios::trunc);
        out << "version=1\npublic_key=" << std::string(64, '0') << "\n"
            << "secret_key=" << std::string(64, 'Z') << "\n";
    }
    connects::IdentityLoadResult rotated;
    EXPECT_TRUE(connects::load_or_create_identity(corrupt.string(), rotated));
    EXPECT_TRUE(rotated.rotated);
    EXPECT_EQ(rotated.note, "corrupt identity file rotated");

#if defined(__linux__)
    // POSIX reports ENOTDIR from stat(<regular-file>/identity.key), which
    // load_or_create_identity must surface instead of treating as absent.
    const auto blocker = dir / "blocker";
    {
        std::ofstream out(blocker, std::ios::binary | std::ios::trunc);
        out << "x";
    }
    connects::IdentityLoadResult uninspectable;
    EXPECT_FALSE(connects::load_or_create_identity(
        (blocker / "identity.key").string(), uninspectable));
    EXPECT_EQ(uninspectable.note.rfind("cannot inspect identity file", 0), 0u);
#endif

    fs::remove_all(dir);
}

#if defined(__linux__)
TEST(ConnectsIdentityTest, FullTempDeviceReportsPersistFailure) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("falcon_connects_identity_full_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    const auto key_path = dir / "identity.key";
    std::error_code ec;
    fs::create_symlink("/dev/full", key_path.string() + ".tmp", ec);
    ASSERT_FALSE(ec) << ec.message();

    connects::IdentityLoadResult result;
    EXPECT_FALSE(connects::load_or_create_identity(key_path.string(), result));
    EXPECT_EQ(result.note, "persist failed: in-memory only");
    fs::remove_all(dir);
}

TEST(ConnectsIdentityTest, RenameAndOpenFailuresAreReported) {
    namespace fs = std::filesystem;
    const auto dir = fs::temp_directory_path() /
        ("falcon_connects_identity_errors_" +
         std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    fs::create_directories(dir);
    std::error_code ec;

    // A directory at the target path makes rename(tmp, target) fail with
    // EISDIR even though the temporary file was written successfully.
    const auto target_is_dir = dir / "target_is_dir";
    fs::create_directories(target_is_dir);
    connects::IdentityLoadResult rename_failure;
    EXPECT_FALSE(connects::load_or_create_identity(target_is_dir.string(),
                                                   rename_failure));
    EXPECT_EQ(rename_failure.note, "persist failed: in-memory only");

    // An existing but unreadable identity file must not be rotated over.
    const auto unreadable = dir / "unreadable.key";
    {
        std::ofstream out(unreadable, std::ios::binary | std::ios::trunc);
        out << "version=1\n";
    }
    fs::permissions(unreadable, fs::perms::none, fs::perm_options::replace, ec);
    ASSERT_FALSE(ec) << ec.message();
    connects::IdentityLoadResult open_failure;
    EXPECT_FALSE(connects::load_or_create_identity(unreadable.string(),
                                                   open_failure));
    EXPECT_EQ(open_failure.note, "cannot open identity file");

    fs::permissions(unreadable, fs::perms::owner_read | fs::perms::owner_write,
                    fs::perm_options::replace, ec);
    fs::remove_all(dir);
}
#endif
