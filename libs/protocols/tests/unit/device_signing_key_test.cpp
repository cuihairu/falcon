//! Independent persisted signing key (DDC-001a): load-or-create idempotence
//! (restart stability), independence from the fingerprint-derived device id
//! (clone machines cannot impersonate), corruption rotation semantics.

#include <falcon/protocols/net/device_signing_key.hpp>

#include <gtest/gtest.h>

#include <array>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#if !defined(_WIN32)
#include <sys/stat.h>
#include <unistd.h>
#else
#include <process.h>
#define getpid _getpid
#endif

namespace {

using falcon::net::load_or_create_signing_key;
using falcon::net::SigningKeyLoadResult;

/// 每用例独立临时目录（用例号隔名字冲突；析构清场）
struct KeyDir {
    std::filesystem::path root;

    explicit KeyDir(const std::string& tag)
    {
        root = std::filesystem::temp_directory_path()
               / ("falcon-sigkey-" + tag + "-" + std::to_string(::getpid()))
               / std::to_string(counter++);
        std::filesystem::remove_all(root);
        std::filesystem::create_directories(root);
    }
    ~KeyDir() { std::filesystem::remove_all(root.parent_path()); }

    std::string key_path() const
    {
        return (root / "device-key.json").generic_string();
    }

    static int counter;
};
int KeyDir::counter = 0;

} // namespace

/// 验收①：重启后签名密钥保持——load-or-create 幂等（同文件同钥）
TEST(DeviceSigningKeyTest, ReloadKeepsSameKey)
{
    KeyDir dir("reload");
    SigningKeyLoadResult first;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), first));
    EXPECT_TRUE(first.created);
    EXPECT_FALSE(first.rotated);

    SigningKeyLoadResult second;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), second));
    EXPECT_FALSE(second.created);
    EXPECT_FALSE(second.rotated);
    EXPECT_EQ(first.record.public_key, second.record.public_key);
    EXPECT_EQ(first.record.secret_key, second.record.secret_key);
}

/// 验收②：签名钥与指纹无关——同指纹双机（各自独立 store）各持不同
/// 签名钥；克隆机签名过不了原机公钥验证，原机签名过得了
TEST(DeviceSigningKeyTest, CloneFingerprintCannotImpersonate)
{
    KeyDir dir("clone");
    // 两台「指纹完全相同」的机器：同一 HardwareFingerprint 只影响
    // device_id 派生；签名钥按各自文件独立生成
    falcon::net::HardwareFingerprint same_fp;
    same_fp.normalized = {0x01, 0x02, 0x05, 'S'};
    same_fp.source = falcon::net::HardwareSource::kDmiTuple;

    falcon::net::DeviceIdentity id_a, id_b;
    ASSERT_TRUE(falcon::net::derive_device_identity_from(same_fp, id_a));
    ASSERT_TRUE(falcon::net::derive_device_identity_from(same_fp, id_b));
    EXPECT_EQ(id_a.public_key, id_b.public_key);  // 指纹同 → 设备码同（克隆成立）

    SigningKeyLoadResult ka, kb;
    ASSERT_TRUE(load_or_create_signing_key(
        (dir.root / "a" / "key.json").string(), ka));
    ASSERT_TRUE(load_or_create_signing_key(
        (dir.root / "b" / "key.json").string(), kb));
    EXPECT_NE(ka.record.public_key, kb.record.public_key);  // 签名钥各自独立

    const std::vector<uint8_t> msg{'a', 'u', 't', 'h'};
    std::array<uint8_t, 64> clone_sig{}, orig_sig{};
    ASSERT_TRUE(falcon::net::ed25519_sign(kb.record.secret_key, msg, clone_sig));
    EXPECT_FALSE(falcon::net::ed25519_verify(ka.record.public_key, msg, clone_sig));
    ASSERT_TRUE(falcon::net::ed25519_sign(ka.record.secret_key, msg, orig_sig));
    EXPECT_TRUE(falcon::net::ed25519_verify(ka.record.public_key, msg, orig_sig));
}

/// 验收③：模块不依赖任何指纹输入——无指纹机器同样持有稳定随机身份
/// （签验闭环 + 重启稳定在 ReloadKeepsSameKey 已钉）
TEST(DeviceSigningKeyTest, WorksWithoutAnyHardwareFingerprint)
{
    KeyDir dir("nofp");
    SigningKeyLoadResult r;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), r));
    EXPECT_GT(r.record.created_at, 0);  // 生成时刻已填（审计字段）
    EXPECT_NE(r.record.public_key, falcon::net::DeviceIdentity{}.public_key);

    const std::vector<uint8_t> msg{'s', 'o', 'l', 'o'};
    std::array<uint8_t, 64> sig{};
    ASSERT_TRUE(falcon::net::ed25519_sign(r.record.secret_key, msg, sig));
    EXPECT_TRUE(falcon::net::ed25519_verify(r.record.public_key, msg, sig));
}

/// 损坏轮换：垃圾文件 / 截断 JSON → rotated=true 重生成，之后载入稳定
TEST(DeviceSigningKeyTest, CorruptFileRotatesAndStaysStable)
{
    KeyDir dir("corrupt");
    SigningKeyLoadResult first;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), first));

    {
        std::ofstream f(dir.key_path(), std::ofstream::trunc);
        f << "{{{not json at all";
    }
    SigningKeyLoadResult rotated;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), rotated));
    EXPECT_TRUE(rotated.created);
    EXPECT_TRUE(rotated.rotated);
    EXPECT_NE(rotated.record.public_key, first.record.public_key);
    EXPECT_FALSE(rotated.note.empty());

    SigningKeyLoadResult after;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), after));
    EXPECT_FALSE(after.rotated);
    EXPECT_EQ(after.record.public_key, rotated.record.public_key);
}

/// 冒认防护：文件公钥字段与种子不匹配（声称持有他钥身份）→ 按损坏轮换
TEST(DeviceSigningKeyTest, ClaimedPubMismatchRotates)
{
    KeyDir dir("mismatch");
    SigningKeyLoadResult orig;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), orig));

    // 合法 JSON + 合法种子，但 public_key 声称另一把钥
    SigningKeyLoadResult other;
    ASSERT_TRUE(load_or_create_signing_key(
        (dir.root / "other.json").generic_string(), other));
    std::ifstream in(dir.key_path());
    std::string body((std::istreambuf_iterator<char>(in)),
                     std::istreambuf_iterator<char>());
    in.close();
    // 换 public_key 字段内容（保持 JSON 可解析、形状合法）
    const std::string wrong_hex(64, 'a');
    auto pos = body.find("\"public_key\"");
    ASSERT_NE(pos, std::string::npos);
    pos = body.find(':', pos);
    ASSERT_NE(pos, std::string::npos);
    const auto start = body.find('"', pos + 1);
    const auto end = body.find('"', start + 1);
    ASSERT_NE(start, std::string::npos);
    ASSERT_NE(end, std::string::npos);
    body.replace(start + 1, end - start - 1, wrong_hex);
    {
        std::ofstream f(dir.key_path(), std::ofstream::trunc);
        f << body;
    }

    SigningKeyLoadResult r;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), r));
    EXPECT_TRUE(r.rotated);
    EXPECT_NE(r.record.public_key, orig.record.public_key);
}

/// 首跑路径：父目录不存在 → 一路创建成功落盘
TEST(DeviceSigningKeyTest, CreatesMissingParentDirectories)
{
    KeyDir dir("deepdir");
    const std::string deep =
        (dir.root / "l1" / "l2" / "l3" / "device-key.json").generic_string();
    SigningKeyLoadResult r;
    ASSERT_TRUE(load_or_create_signing_key(deep, r));
    EXPECT_TRUE(r.created);
    EXPECT_TRUE(std::filesystem::exists(deep));
}

/// 空路径：返回 false（不产生任何副作用）
TEST(DeviceSigningKeyTest, EmptyPathFails)
{
    SigningKeyLoadResult r;
    EXPECT_FALSE(load_or_create_signing_key("", r));
    EXPECT_FALSE(r.created);
}

/// 落盘权限收紧（POSIX：0600；Windows 无权限位语义，跳过）
#if !defined(_WIN32)
TEST(DeviceSigningKeyTest, FilePermissionsRestrictedOnPosix)
{
    KeyDir dir("perms");
    SigningKeyLoadResult r;
    ASSERT_TRUE(load_or_create_signing_key(dir.key_path(), r));
    struct stat st{};
    ASSERT_EQ(::stat(dir.key_path().c_str(), &st), 0);
    EXPECT_EQ(st.st_mode & 0777, 0600);
    // tmp 中转文件不残留
    EXPECT_FALSE(std::filesystem::exists(dir.key_path() + ".tmp"));
}
#endif
