/**
 * @file device_group.hpp
 * @brief 无主设备组：成员表复制态 + 一次性签名邀请（todo DDC-007/007a）
 * @author Falcon Team
 * @date 2026-12-05
 *
 * 设计（docs/design/device-direct-connection.md §2/§7.4 + DDC-009 暂行
 * 治理）：组没有「主设备」——每个成员各持一份**带版本的成员表副本**，
 * 任意在册成员都能扩展它（发起成员变更），变更以「应用后版本号」为序
 * 在副本间传播（传输面属 DDC-007c，本模块只定义复制语义）：
 *   - 版本等于本地版本 + 1 → 入账（kApplied）
 *   - 版本低于本地        → 旧包，幂等忽略（kDuplicate）
 *   - 版本等于本地        → 同指纹重投幂等（kDuplicate）；
 *                           异指纹并发分叉（kFork，DDC-012）
 *   - 版本跳档            → 本地缺前置变更，应向同伴拉快照（kGap）
 *   - 链上自相矛盾        → 拒绝且不推进版本（kMalformed）
 * 任一成员离线不阻塞其余成员的成员表操作——「不依赖某一台常在线的主
 * 设备」的验收即由副本收敛用例钉死。
 *
 * 邀请（DDC-007a）：任一在册成员可用其设备身份私钥（Ed25519，
 * device_id 模块）签发**一次性、可撤销、有时效**的入组邀请。消费前
 * 双重校验：验签（邀请未被篡改且确由所声称成员签发）+ 签发者**仍是**
 * 目标组在册成员（成员被移除后其未消费邀请即刻失效）。撤销状态落在
 * 本地台账，跨设备撤销传播属 DDC-010 链路。
 *
 * 成员表副本与台账均为纯内存态；持久化（DDC-011）在 snapshot()/
 * import_snapshot() 之上落盘。同一版本的并发分叉（两副本离线各自 +1）
 * 在 apply 入口以「版本门 + 内容指纹」暴露为 kFork（DDC-012）：指纹
 * 一致 = 重投幂等（kDuplicate），不一致 = 冲突可检测（kFork）。指纹
 * 本体是归一化变更字段的确定性序列化（change_identity），跨副本可比。
 *
 * 接缝风格与 peer_punch 一致：时钟源可注入（测试驱动过期/时效路径），
 * 全部入口一把互斥（RPC 工作线程并发调用）。
 */

#pragma once

#include <falcon/protocols/net/device_id.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace falcon::net {

/// 约定：成员 device_id 一律为 Ed25519 公钥的 64 位小写 hex（入口统一
/// 归一化，杜绝大小写双写导致的「同一设备两个身份」）
struct GroupMember {
    std::string device_id;       ///< 成员设备身份（64 hex 小写）
    std::string name;            ///< 显示名（可空）
    std::int64_t joined_at = 0;  ///< 入组时刻（epoch 秒）
    std::string added_by;        ///< 邀入成员 device_id（创建者自加入时同 device_id）
};

/// 一次成员变更（成员表复制的传播单元；DDC-007c 经传输面投递）
struct GroupChange {
    enum class Op { kAdd = 0, kRemove };

    Op op = Op::kAdd;
    std::string group_id;
    /// 本变更**应用后**的成员表版本（从 1 起；版本门以此为序）
    std::int64_t version = 0;
    /// kAdd：完整新成员；kRemove：只用 device_id
    GroupMember member;
    /// 发起变更的成员（无主模型：任意在册成员，不限角色）
    std::string actor_id;
};

enum class ApplyChangeStatus {
    kApplied = 0,    ///< 已入账，本地版本推进
    kDuplicate,      ///< 版本不高于本地（重投/旧包），幂等忽略
    kGap,            ///< 版本跳档，本地缺前置变更（向同伴拉快照补齐）
    kUnknownGroup,   ///< 本地无此组（可经快照导入种子补齐）
    kMalformed,      ///< 链上自相矛盾（加已在册成员/删不在册成员/字段缺失/非在册 actor）——不入账不推进版本
    kFork,           ///< 版本相同而内容指纹不同（离线并发分叉，DDC-012）——不入账不推进版本
};

/**
 * @brief 变更内容指纹（DDC-012 分叉检测锚）。
 *
 * 对归一化（device_id/actor 小写）后的全部变更字段做长度前缀序列化，
 * 确定性且跨副本可比：同版本两次投递指纹一致 = 重投（kDuplicate），
 * 不一致 = 并发分叉（kFork）。仲裁规则「指纹字典序小者胜」即以该串
 * 比较实现（group_sync 层）。
 */
std::string change_identity(const GroupChange& change);

/// 一份组状态（成员表副本的完整内容）
struct DeviceGroupState {
    std::string group_id;
    std::string name;
    /// 成员表版本（每次成员变更 +1，创建即 1）
    std::int64_t version = 0;
    std::vector<GroupMember> members;
};

/**
 * @brief 本端持有的组状态集合（每组成员表副本；纯逻辑，可多组）。
 *
 * 本地操作（create/add/remove）直接推进本地副本版本并返回带版本的
 * 变更对象（调用方负责广播）；远端变更经 apply_remote_change 以版本
 * 门入账。末位成员被移除 = 组就地解散（本地与远端路径同一确定性规则）。
 */
class DeviceGroupStore {
public:
    /// @param now epoch 秒时钟源（joined_at 用；测试注入驱动）
    explicit DeviceGroupStore(std::function<std::int64_t()> now = {});

    /// 创建命名设备组：creator 成为首个成员、版本 1。组内不记录任何
    /// 「主设备/所有者」语义。空组名/空 creator → std::invalid_argument。
    DeviceGroupState create_group(const std::string& name,
                                  const std::string& creator_id,
                                  const std::string& creator_name);

    /// 本地视角发起「加入成员」：actor 必须在册（新设备自身尚未在册，
    /// 其入组由邀请流程的成员侧代为发起，DDC-007b）。返回带新版本的
    /// 变更对象（供广播）。
    /// 非法输入 / 非在册 actor / 目标已在册 → std::invalid_argument。
    GroupChange add_member(const std::string& group_id,
                           const GroupMember& member,
                           const std::string& actor_id);

    /// 本地视角发起「移除成员」（含自退组）。目标不在册 →
    /// std::invalid_argument；末位成员被移除即解散（组从本副本消失）。
    GroupChange remove_member(const std::string& group_id,
                              const std::string& device_id,
                              const std::string& actor_id);

    /// 对端变更入账（版本门 + 幂等去重；语义见 ApplyChangeStatus）。
    ApplyChangeStatus apply_remote_change(const GroupChange& change);

    /// 快照导出（复制种子 / 补 kGap 缺口 / DDC-011 持久化数据源）。
    /// 未知组返回 false。
    bool snapshot(const std::string& group_id, DeviceGroupState& out) const;

    /// 快照导入：本地无此组 → 种子；同组且版本更高 → 整表替换；版本
    /// 相等仅当 allow_equal_version（DDC-012 分叉仲裁面：group_sync 的
    /// receive_snapshot 传 true，胜者整表替换败者表）→ 整表替换；其余
    /// （旧快照/同版本默认/结构非法）幂等忽略返回 false。同版本替换
    /// 一并清掉变更指纹锚（快照不携带变更链）。
    bool import_snapshot(const DeviceGroupState& state,
                         bool allow_equal_version = false);

    /// 全部组的副本快照（锁内拷贝）
    std::vector<DeviceGroupState> groups() const;

    /// 当前版本的产生变更指纹（kFork 仲裁用）：本地操作/远端入账后随
    /// 版本记录；快照导入（整表替换）后未知返回空串——未知时同版本
    /// 投递按保守 kDuplicate 处理（无法证伪分叉，不误报）。
    std::string last_change_identity(const std::string& group_id) const;

private:
    std::function<std::int64_t()> now_;
    mutable std::mutex mutex_;  ///< mutable：const 快照入口（groups()）同锁
    std::map<std::string, DeviceGroupState> groups_;
    /// 组 id → 产生当前版本之变更的指纹（组解散/快照替换即清）
    std::map<std::string, std::string> last_identity_;
};

/* ------------------------------------------------------------------ */
/* 入组邀请（DDC-007a）                                                */
/* ------------------------------------------------------------------ */

/// 一份入组邀请（载荷字段；签名见 SignedGroupInvite）
struct GroupInvite {
    std::string group_id;
    /// 一次性邀请码（32 hex 随机；消费一次即作废）
    std::string code;
    /// 签发成员 device_id（64 hex 小写）
    std::string issued_by;
    std::int64_t created_at = 0;
    /// 失效时刻（epoch 秒；now >= expires_at 即拒——「过期邀请无法使用」）
    std::int64_t expires_at = 0;
};

/// 签名邀请 = 载荷 + Ed25519 签名（签发者设备身份私钥）+ 验签锚点
struct SignedGroupInvite {
    GroupInvite invite;
    /// 签发者公钥（64 hex；必须与 invite.issued_by 一致，双重校验）
    std::string issuer_public_key;
    /// Ed25519 签名（128 hex）
    std::string signature;
};

enum class InviteIssueError {
    kNone = 0,
    kUnknownGroup,  ///< 本地无此组
    kNotMember,     ///< 签发者不在册（不可信成员不得签发）
    kBadKey,        ///< 私钥与所声称 device_id 不匹配（占有性证明失败）
};

struct InviteIssueResult {
    SignedGroupInvite invite;
    InviteIssueError error = InviteIssueError::kNone;
    bool ok() const { return error == InviteIssueError::kNone; }
};

enum class InviteRedeemStatus {
    kAccepted = 0,     ///< 校验全过且一次性消费落账（调用方随后执行入组）
    kMalformed,        ///< 字段缺失 / hex 非法 / 公钥与签发者不一致
    kBadSignature,     ///< 验签失败（内容被改 / 伪签）
    kUnknownGroup,     ///< 本地无此组
    kIssuerNotMember,  ///< 签发者已不在成员表（其未消费邀请即刻失效）
    kExpired,          ///< 超过 expires_at
    kRevoked,          ///< 已被显式撤销
    kUsed,             ///< 一次性已消费（重放拒绝）
};

/**
 * @brief 邀请台账：签发（成员资格 + 密钥占有性证明）、撤销（任意在册
 * 成员，幂等）、消费（验签 → 在册 → 时效 → 一次性，全过才放行）。
 *
 * 消费校验次序（确定序，测试钉死）：结构 → 验签 → 组在册 → 签发者在
 * 册 → 已用/已撤/过期。成员表数据源即注入的 DeviceGroupStore 副本。
 */
class GroupInviteLedger {
public:
    /// @param groups 成员表复制态（签发资格与消费校验的成员数据源）
    /// @param now epoch 秒时钟源（TTL 判定；测试注入）
    explicit GroupInviteLedger(DeviceGroupStore& groups,
                               std::function<std::int64_t()> now = {});

    /// 签发：issuer 必须在册且 issuer_secret 能推出其声称的公钥
    /// （占有性证明）。ttl_seconds <= 0 → std::invalid_argument。
    InviteIssueResult issue_invite(const std::string& group_id,
                                   const std::string& issuer_id,
                                   const std::array<uint8_t, kDeviceSecretBytes>& issuer_secret,
                                   int ttl_seconds);

    /// 撤销：actor 必须是目标组在册成员（DDC-009 暂行治理：任意可信
    /// 成员可撤）。未知码 / 非在册 actor → false；重复撤销幂等 true。
    bool revoke_invite(const std::string& code, const std::string& actor_id);

    /// 消费校验（次序见类注释）；kAccepted 时一次性消费已落账。
    InviteRedeemStatus redeem_invite(const SignedGroupInvite& invite);

private:
    struct Record {
        SignedGroupInvite invite;
        bool revoked = false;
        bool used = false;
    };

    DeviceGroupStore& groups_;
    std::function<std::int64_t()> now_;
    std::mutex mutex_;
    std::map<std::string, Record> by_code_;
};

/// 签名载荷（本模块自定义，非线协议承诺）：版本标 + 载荷字段 + 定界
/// 字节 + 大端时间戳。签发/验签共用同一构造（canonical bytes）。
std::vector<uint8_t> make_invite_payload(const GroupInvite& invite);

/* ------------------------------------------------------------------ */
/* 凭邀请入组（todo DDC-007b 模块级）                                   */
/* ------------------------------------------------------------------ */

/// 加入设备身份占有性证明失败（私钥推不出所声称 device_id）
enum class InviteJoinError {
    kNone = 0,
    kBadKey,
    /// 主持成员不在册（新设备自身尚未在册，入组须由在册成员代为入账）
    kHostNotMember,
    /// 加入设备已在目标组（重入拒绝）
    kAlreadyMember,
    kMalformed,
    kBadSignature,
    kUnknownGroup,
    kIssuerNotMember,
    kExpired,
    kRevoked,
    kUsed,
};

struct InviteJoinResult {
    /// kNone 时有定义：入组变更（带新版本，供版本门广播，DDC-007c）
    GroupChange change;
    InviteJoinError error = InviteJoinError::kNone;
    bool ok() const { return error == InviteJoinError::kNone; }
};

/**
 * @brief 新设备凭邀请加入设备组（成员侧主持）。
 *
 * 流程次序（错误不烧码——一次性消费只发生在全部预检通过后）：
 *   1. 加入设备身份占有性证明（joining_secret 须推出 joining_device_id）
 *   2. 目标组在册 + host_member 在册 + 加入设备未在组（重入拒绝）
 *   3. redeem（验签/签发者在册/时效/一次性，全过才消费）
 *   4. add_member 入账——成员落在 invite.group_id（只加入对应组，别组
 *      不受影响），added_by/actor = 主持成员
 *
 * 跨机交换（邀请如何送达、身份如何互换）属 DDC-007b/c 的传输面，本
 * 函数只钉「有效邀请 + 身份验证 → 只入对应组；重放/无效邀请拒收且
 * 不烧码」的成员侧语义。
 */
InviteJoinResult join_with_invite(GroupInviteLedger& ledger,
                                  DeviceGroupStore& groups,
                                  const SignedGroupInvite& invite,
                                  const std::string& host_member_id,
                                  const std::string& joining_device_id,
                                  const std::array<uint8_t, kDeviceSecretBytes>& joining_secret,
                                  const std::string& joining_name = {});

/**
 * @brief 入组握手证明文的规范形（DDC-007b 真信道握手两端共用）。
 *
 * 加入设备对本函数输出 Ed25519 签名（私钥不出设备），主持成员以加入
 * 设备**声称的 device_id**（即其 Ed25519 公钥 hex）验签——占有性证明
 * 与本次邀请绑定一步完成（签名文含邀请码，换邀请签名即失效）。
 * 设备 id 64 hex + 邀请码 32 hex 定长在前，名字收尾无歧义。
 */
std::string invite_join_proof_message(const SignedGroupInvite& invite,
                                      const std::string& joining_device_id,
                                      const std::string& joining_name);

/**
 * @brief 远端入组接受（真信道握手的主持成员侧）。
 *
 * 与 join_with_invite 完全相同的预检/消费/入账序列，只把占有性证明
 * 从「secret 推出 id」换成「证明文签名验签」（验签公钥 = 加入设备
 * 声称的 device_id）。验签失败 = kBadKey 不烧码；其后组在册/主持在册/
 * 重入预检与 redeem 次序、错误映射逐一相同。
 */
InviteJoinResult accept_remote_join(GroupInviteLedger& ledger,
                                    DeviceGroupStore& groups,
                                    const SignedGroupInvite& invite,
                                    const std::string& host_member_id,
                                    const std::string& joining_device_id,
                                    const std::array<uint8_t, 64>& proof_signature,
                                    const std::string& joining_name = {});

} // namespace falcon::net
