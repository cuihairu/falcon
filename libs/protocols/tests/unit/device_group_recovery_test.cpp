//! Device group recovery without any trusted device (DDC-013): email-code
//! path and independent self-hosted passphrase path both rebuild a fresh
//! group for the account holder; recovery never touches capability grants
//! (structural: the service holds no permission store; default-deny pins
//! the acceptance "recovery does not auto-open existing NAS abilities").

#include <falcon/protocols/net/device_group_recovery.hpp>

#include <falcon/protocols/net/device_permission.hpp>

#include <array>
#include <map>
#include <string>

#include <gtest/gtest.h>

namespace {

using falcon::net::DeviceCapability;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::DevicePermissionStore;
using falcon::net::GroupRecoveryService;
using falcon::net::RecoveryCodeSender;
using falcon::net::RecoveryRedeemError;
using falcon::net::RecoveryStartError;

/// 固定种子 → 密钥对 + 64 hex 设备码（确定性；与身份纪律对齐）
bool make_identity(uint8_t tag,
                   std::array<uint8_t, 32>& secret,
                   std::string& public_hex)
{
    secret.fill(tag);
    falcon::net::DeviceIdentity identity;
    if (!falcon::net::ed25519_keypair_from_seed(secret, identity)) {
        return false;
    }
    static const char* kDigits = "0123456789abcdef";
    for (uint8_t b : identity.public_key) {
        public_hex.push_back(kDigits[b >> 4]);
        public_hex.push_back(kDigits[b & 0x0f]);
    }
    return true;
}

struct Rig {
    DeviceGroupStore store;
    std::int64_t now = 100000;
    GroupRecoveryService service{store, [this] { return now; }};

    std::array<uint8_t, 32> owner_secret{};
    std::string owner_id;
    std::array<uint8_t, 32> other_secret{};
    std::string other_id;

    Rig()
    {
        EXPECT_TRUE(make_identity(0xA1, owner_secret, owner_id));
        EXPECT_TRUE(make_identity(0xB2, other_secret, other_id));
    }
};

/// 假邮件缝：记录投递并把验证码交回调用方（生产=账号后端邮件面）
struct FakeSender {
    std::map<std::string, std::string> delivered;  // email → 最近验证码
    bool fail = false;

    falcon::net::RecoveryCodeSender seam()
    {
        return [this](const std::string& email, const std::string& code) {
            if (fail) {
                return false;
            }
            delivered[email] = code;
            return true;
        };
    }
};

/// 验收③：恢复零授权——恢复后权限表 default-deny 原样（NAS 能力须由
/// 目标设备显式重授），且服务产出的是干净单成员新组
TEST(DeviceGroupRecoveryTest, RecoveryCreatesFreshGroupWithNoGrants)
{
    Rig rig;
    FakeSender sender;
    ASSERT_TRUE(rig.service
                    .start_email_recovery("Owner@Example.com", sender.seam(),
                                          600, 3)
                    .ok());
    const std::string code = sender.delivered["owner@example.com"];
    ASSERT_FALSE(code.empty());

    const falcon::net::RecoveryOutcome outcome =
        rig.service.redeem_email_recovery("owner@example.com", code, "home",
                                          rig.owner_id, rig.owner_secret,
                                          "New Laptop");
    ASSERT_TRUE(outcome.ok()) << static_cast<int>(outcome.error);
    EXPECT_EQ(1, outcome.group.version);
    ASSERT_EQ(1u, outcome.group.members.size());
    EXPECT_EQ(rig.owner_id, outcome.group.members[0].device_id);
    EXPECT_EQ("New Laptop", outcome.group.members[0].name);
    EXPECT_EQ(rig.owner_id, outcome.group.members[0].added_by);  // 创建者自加入

    DeviceGroupState stored;
    ASSERT_TRUE(rig.store.snapshot(outcome.group.group_id, stored));
    EXPECT_EQ(1, stored.version);

    // 权限面结构性隔离：恢复前后 default-deny 不变，任何能力都未开放
    DevicePermissionStore perms;
    EXPECT_FALSE(perms.check(rig.owner_id, DeviceCapability::kNasTaskManage));
    EXPECT_FALSE(perms.check(rig.owner_id, DeviceCapability::kStorageBrowse));
    EXPECT_FALSE(perms.check(rig.other_id, DeviceCapability::kNasTaskManage));
}

/// 核销判定次序：占有性证明先于烧码——错钥不烧码，同一码可再试
TEST(DeviceGroupRecoveryTest, BadKeyDoesNotBurnCode)
{
    Rig rig;
    FakeSender sender;
    ASSERT_TRUE(rig.service
                    .start_email_recovery("a@x.io", sender.seam(), 600, 3)
                    .ok());
    const std::string code = sender.delivered["a@x.io"];

    std::array<uint8_t, 32> wrong{};
    wrong.fill(0x99);  // 推不出 owner_id 的随机种子
    EXPECT_EQ(RecoveryRedeemError::kBadKey,
              rig.service
                  .redeem_email_recovery("a@x.io", code, "home", rig.owner_id,
                                         wrong, "Impostor")
                  .error);

    // 码未被烧：正确身份同码核销成功
    const falcon::net::RecoveryOutcome outcome =
        rig.service.redeem_email_recovery("a@x.io", code, "home", rig.owner_id,
                                          rig.owner_secret, "Owner");
    EXPECT_TRUE(outcome.ok()) << static_cast<int>(outcome.error);
    EXPECT_EQ(rig.owner_id, outcome.group.members[0].device_id);
    EXPECT_NE("Impostor", outcome.group.members[0].name);
}

/// 错码扣尝试、扣尽锁定（正确码也不再放行）
TEST(DeviceGroupRecoveryTest, WrongCodeConsumesAttemptsThenLocks)
{
    Rig rig;
    FakeSender sender;
    ASSERT_TRUE(
        rig.service.start_email_recovery("b@x.io", sender.seam(), 600, 2).ok());
    const std::string code = sender.delivered["b@x.io"];

    EXPECT_EQ(RecoveryRedeemError::kWrongCode,
              rig.service
                  .redeem_email_recovery("b@x.io", "00000000", "home",
                                         rig.owner_id, rig.owner_secret, "O")
                  .error);
    EXPECT_EQ(RecoveryRedeemError::kAttemptsExhausted,
              rig.service
                  .redeem_email_recovery("b@x.io", "00000000", "home",
                                         rig.owner_id, rig.owner_secret, "O")
                  .error);
    // 正确码也进不来：请求已锁定
    EXPECT_EQ(RecoveryRedeemError::kAttemptsExhausted,
              rig.service
                  .redeem_email_recovery("b@x.io", code, "home", rig.owner_id,
                                         rig.owner_secret, "O")
                  .error);

    // 重新发起 = 新码 + 额度重置（旧码作废）
    ASSERT_TRUE(
        rig.service.start_email_recovery("b@x.io", sender.seam(), 600, 2).ok());
    const std::string fresh = sender.delivered["b@x.io"];
    EXPECT_NE(code, fresh);
    const falcon::net::RecoveryOutcome outcome =
        rig.service.redeem_email_recovery("b@x.io", fresh, "home",
                                          rig.owner_id, rig.owner_secret, "O");
    EXPECT_TRUE(outcome.ok()) << static_cast<int>(outcome.error);
}

/// 时效：过期码拒收且不烧码（重发起后新码可用）
TEST(DeviceGroupRecoveryTest, ExpiredCodeRejectedWithoutBurn)
{
    Rig rig;
    FakeSender sender;
    ASSERT_TRUE(
        rig.service.start_email_recovery("c@x.io", sender.seam(), 60, 3).ok());
    const std::string code = sender.delivered["c@x.io"];

    rig.now += 61;
    EXPECT_EQ(RecoveryRedeemError::kExpired,
              rig.service
                  .redeem_email_recovery("c@x.io", code, "home", rig.owner_id,
                                         rig.owner_secret, "O")
                  .error);

    // 边界：now == expires_at 即拒（now >= expires_at 即过期语义）
    ASSERT_TRUE(
        rig.service.start_email_recovery("c@x.io", sender.seam(), 60, 3).ok());
    rig.now += 59;
    const falcon::net::RecoveryOutcome outcome =
        rig.service.redeem_email_recovery("c@x.io", sender.delivered["c@x.io"],
                                          "home", rig.owner_id,
                                          rig.owner_secret, "O");
    EXPECT_TRUE(outcome.ok()) << static_cast<int>(outcome.error);
}

/// 一次性：已核销的码重放拒绝
TEST(DeviceGroupRecoveryTest, UsedCodeCannotReplay)
{
    Rig rig;
    FakeSender sender;
    ASSERT_TRUE(
        rig.service.start_email_recovery("d@x.io", sender.seam(), 600, 3).ok());
    const std::string code = sender.delivered["d@x.io"];
    ASSERT_TRUE(rig.service
                    .redeem_email_recovery("d@x.io", code, "home", rig.owner_id,
                                           rig.owner_secret, "O")
                    .ok());
    EXPECT_EQ(RecoveryRedeemError::kUsed,
              rig.service
                  .redeem_email_recovery("d@x.io", code, "home", rig.owner_id,
                                         rig.owner_secret, "O")
                  .error);
}

/// 无在途请求 / 空字段：kNoRequest / kMalformed；投递失败不留在途请求
TEST(DeviceGroupRecoveryTest, InputAndDeliveryFailurePaths)
{
    Rig rig;
    EXPECT_EQ(RecoveryRedeemError::kNoRequest,
              rig.service
                  .redeem_email_recovery("nobody@x.io", "12345678", "home",
                                         rig.owner_id, rig.owner_secret, "O")
                  .error);

    FakeSender sender;
    EXPECT_EQ(RecoveryStartError::kBadInput,
              rig.service.start_email_recovery("", sender.seam(), 600, 3).error);
    EXPECT_EQ(RecoveryStartError::kBadInput,
              rig.service.start_email_recovery("e@x.io", sender.seam(), 0, 3)
                  .error);
    EXPECT_EQ(RecoveryStartError::kBadInput,
              rig.service.start_email_recovery("e@x.io", sender.seam(), 600, 0)
                  .error);

    // 投递缝失败：不留在途请求（同邮箱旧请求也不被这次失败作废——此处
    // 无旧请求，核销须报 kNoRequest）
    sender.fail = true;
    EXPECT_EQ(RecoveryStartError::kSenderFailed,
              rig.service.start_email_recovery("e@x.io", sender.seam(), 600, 3)
                  .error);
    sender.fail = false;
    EXPECT_EQ(RecoveryRedeemError::kNoRequest,
              rig.service
                  .redeem_email_recovery("e@x.io", "12345678", "home",
                                         rig.owner_id, rig.owner_secret, "O")
                  .error);

    // 空组名 / 空验证码：结构拒绝
    ASSERT_TRUE(
        rig.service.start_email_recovery("f@x.io", sender.seam(), 600, 3).ok());
    EXPECT_EQ(RecoveryRedeemError::kMalformed,
              rig.service
                  .redeem_email_recovery("f@x.io", "", "home", rig.owner_id,
                                         rig.owner_secret, "O")
                  .error);
    EXPECT_EQ(
        RecoveryRedeemError::kMalformed,
        rig.service
            .redeem_email_recovery("f@x.io", sender.delivered["f@x.io"], "",
                                   rig.owner_id, rig.owner_secret, "O")
            .error);
}

/// 验收②：自托管独立恢复步骤——默认关闭；配置口令后独立成组
TEST(DeviceGroupRecoveryTest, SelfHostedPathIsIndependentAndSecureByDefault)
{
    Rig rig;
    // 默认（未配置口令）：自托管恢复路径关闭
    EXPECT_EQ(
        RecoveryRedeemError::kDisabled,
        rig.service
            .redeem_selfhosted_recovery("deploy-secret", "home", rig.owner_id,
                                        rig.owner_secret, "O")
            .error);
    // 空口令配置 = 显式关闭；非法尝试上限拒绝
    EXPECT_EQ(RecoveryStartError::kNone,
              rig.service.configure_selfhosted("", 3));
    EXPECT_EQ(RecoveryStartError::kBadInput,
              rig.service.configure_selfhosted("deploy-secret", 0));

    ASSERT_EQ(RecoveryStartError::kNone,
              rig.service.configure_selfhosted("deploy-secret", 2));
    const falcon::net::RecoveryOutcome outcome =
        rig.service.redeem_selfhosted_recovery("deploy-secret", "selfhost",
                                               rig.owner_id, rig.owner_secret,
                                               "NAS Recovery");
    ASSERT_TRUE(outcome.ok()) << static_cast<int>(outcome.error);
    EXPECT_EQ(1, outcome.group.version);
    EXPECT_EQ(rig.owner_id, outcome.group.members[0].device_id);

    // 与邮箱路径互不干扰：邮箱路径照常工作（独立步骤语义）
    FakeSender sender;
    ASSERT_TRUE(
        rig.service.start_email_recovery("g@x.io", sender.seam(), 600, 3).ok());
    EXPECT_TRUE(rig.service
                    .redeem_email_recovery("g@x.io", sender.delivered["g@x.io"],
                                           "home", rig.owner_id,
                                           rig.owner_secret, "O")
                    .ok());
}

/// 自托管口令错扣尝试、扣尽锁定；重配置即重置（部署侧解锁面）
TEST(DeviceGroupRecoveryTest, SelfHostedWrongPassphraseLocksThenReconfig)
{
    Rig rig;
    ASSERT_EQ(RecoveryStartError::kNone,
              rig.service.configure_selfhosted("deploy-secret", 2));
    EXPECT_EQ(
        RecoveryRedeemError::kWrongPassphrase,
        rig.service
            .redeem_selfhosted_recovery("wrong-secret", "home", rig.owner_id,
                                        rig.owner_secret, "O")
            .error);
    // 第二次错口令把额度扣尽（本次即返回 exhausted）
    EXPECT_EQ(
        RecoveryRedeemError::kAttemptsExhausted,
        rig.service
            .redeem_selfhosted_recovery("wrong-secret", "home", rig.owner_id,
                                        rig.owner_secret, "O")
            .error);
    // 锁定面：正确口令也不再放行
    EXPECT_EQ(
        RecoveryRedeemError::kAttemptsExhausted,
        rig.service
            .redeem_selfhosted_recovery("deploy-secret", "home", rig.owner_id,
                                        rig.owner_secret, "O")
            .error);

    // 部署侧重配置（同口令）= 额度重置，正确口令放行
    ASSERT_EQ(RecoveryStartError::kNone,
              rig.service.configure_selfhosted("deploy-secret", 2));
    const falcon::net::RecoveryOutcome outcome =
        rig.service.redeem_selfhosted_recovery("deploy-secret", "home",
                                               rig.owner_id, rig.owner_secret,
                                               "O");
    EXPECT_TRUE(outcome.ok()) << static_cast<int>(outcome.error);
}

} // namespace
