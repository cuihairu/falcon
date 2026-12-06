// ============================================================================
// falcon-invite-driver：DDC-007b 跨机真机验收驱动（邀请入组走真加密信道）。
//
// 两侧驱动共用一枚二进制：
//   host   —— 建两组 + 签发两份邀请落盘（跨机带外送达），按 --acts 顺序
//             逐幕开 relay 信令 + DTLS 通道挂 mux（bind_group/bind_invites）
//             收入组请求；幕间通道整段析构 + 500ms settle（relay 节点绑定
//             一节点一连接，DDC-006 同款）。
//   joiner —— 读邀请文件，开受端通道挂 mux（bind_group/bind_invite_acks），
//             按 --script 走验收剧本：
//               join   有效邀请入组 → ack kNone → 组同步收敛 → 别组不可见
//                      → 原样重放 kAlreadyMember → 伪证签名 kBadKey
//               reuse  已烧码复用 kUsed → 篡改签名 kBadKey（无效邀请拒收面）
//               honest 新邀请诚实证明 → ack kNone → 收敛入组
//
// 行协议（编排方逐行解析）：
//   NODE <swarm-id>            swarm 节点 id（relay IDENT 面）
//   DEVICE <64hex>             设备 id = Ed25519 公钥 hex（组层身份）
//   CREATED group=<gid> other=<oid>
//   INVITE-WRITTEN <path> group=<gid>
//   ACT <i> peer-swarm=<id> peer-device=<id>
//   OPEN-OK act=<i> | OPEN-FAIL act=<i> err=<name>
//   REQUEST act=<i> from=<dev> error=<name> version=<n>
//   FINAL members=<n> version=<v>
//   HOST-DONE
//   INVITE-LOADED group=<gid> code=<code> issuer=<dev>
//   ACK error=<name> group=<gid> version=<n>
//   FACE <name> ok|fail detail
//   CONVERGED group=<gid> version=<v> members=<n>
//   ISOLATION ok|fail other=<oid>
//   JOINER-DONE rc=<n>
//
// 退出码：0=全脸过；2=用法错；3=开通道/信令失败；4=剧本脸失败。
//
// 身份：swarm pem（PKCS#8 Ed25519）同时供两层——private_seed 32 字节即
// Ed25519 种子，protocols 层由种子重推密钥对，device_id = 公钥 hex（64）。
// 同一 pem 跨跑两层身份都稳定（与 DDC-002/006 的 node id 同源）。
// ============================================================================

#include <falcon/protocols/net/device_channel.hpp>
#include <falcon/protocols/net/device_group.hpp>
#include <falcon/protocols/net/device_id.hpp>
#include <falcon/protocols/net/group_channel.hpp>

#include "client/relay_signaling_channel.hpp"
#include "client/swarm_client.hpp"
#include "client/swarm_key_store.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

namespace {

using falcon::net::DeviceCapability;
using falcon::net::DeviceChannelConfig;
using falcon::net::DeviceChannelSession;
using falcon::net::DeviceGroupState;
using falcon::net::DeviceGroupStore;
using falcon::net::DeviceIdentity;
using falcon::net::DevicePermissionStore;
using falcon::net::GroupChange;
using falcon::net::GroupChangeApplier;
using falcon::net::GroupChangeBroadcaster;
using falcon::net::GroupInviteLedger;
using falcon::net::InviteJoinAck;
using falcon::net::InviteJoinError;
using falcon::net::InviteJoinRequest;
using falcon::net::InviteJoinResult;
using falcon::net::PermissionChange;
using falcon::net::PermissionChangeApplier;
using falcon::net::PermissionChangeBroadcaster;
using falcon::net::SignedGroupInvite;
using falcon::net::SyncChannelMux;
using falcon::swarm::RelaySignalingChannel;
using falcon::swarm::RelaySignalingConfig;
using falcon::swarm::SwarmClient;
using falcon::swarm::SwarmClientConfig;
using falcon::swarm::SwarmKeyMaterial;
using falcon::swarm::SwarmRelayClient;
using falcon::swarm::load_or_create_swarm_key;

std::unique_ptr<SwarmRelayClient> make_relay_client(const std::string& host,
                                                    int port,
                                                    const std::string& token,
                                                    const SwarmKeyMaterial& key)
{
    SwarmRelayClient::Config cfg;
    cfg.host = host;
    cfg.port = static_cast<std::uint16_t>(port);
    cfg.bearer_token = token;
    cfg.private_seed = key.private_seed;
    cfg.public_key_der = key.public_key_der;
    cfg.connect_timeout = std::chrono::milliseconds(2000);
    cfg.ident_timeout = std::chrono::milliseconds(2000);
    cfg.open_timeout = std::chrono::milliseconds(3000);
    cfg.ping_interval = std::chrono::milliseconds(1000);
    return std::make_unique<SwarmRelayClient>(cfg);
}

bool wait_signaling_ready(RelaySignalingChannel& channel, int timeout_ms)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (channel.signaling_ready()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    return channel.signaling_ready();
}

const char* error_name(InviteJoinError error)
{
    switch (error) {
    case InviteJoinError::kNone: return "kNone";
    case InviteJoinError::kBadKey: return "kBadKey";
    case InviteJoinError::kHostNotMember: return "kHostNotMember";
    case InviteJoinError::kAlreadyMember: return "kAlreadyMember";
    case InviteJoinError::kMalformed: return "kMalformed";
    case InviteJoinError::kBadSignature: return "kBadSignature";
    case InviteJoinError::kUnknownGroup: return "kUnknownGroup";
    case InviteJoinError::kIssuerNotMember: return "kIssuerNotMember";
    case InviteJoinError::kExpired: return "kExpired";
    case InviteJoinError::kRevoked: return "kRevoked";
    case InviteJoinError::kUsed: return "kUsed";
    }
    return "kUnknown";
}

std::string to_hex(const std::array<uint8_t, 32>& bytes)
{
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (uint8_t b : bytes) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0x0f]);
    }
    return out;
}

void hold_window(int ms)
{
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
}

/* ---- 邀请文件（跨机带外送达的透明文本形态） ---- */

struct InviteFile {
    SignedGroupInvite invite;
    std::string other_group_id;
};

bool write_invite_file(const std::string& path, const SignedGroupInvite& invite,
                       const std::string& other_group_id, std::string* error)
{
    std::ofstream out(path, std::ios::trunc);
    if (!out) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    out << "falcon-invite 1\n"
        << "group_id " << invite.invite.group_id << "\n"
        << "other_group_id " << other_group_id << "\n"
        << "code " << invite.invite.code << "\n"
        << "issued_by " << invite.invite.issued_by << "\n"
        << "issuer_public_key " << invite.issuer_public_key << "\n"
        << "created_at " << invite.invite.created_at << "\n"
        << "expires_at " << invite.invite.expires_at << "\n"
        << "signature " << invite.signature << "\n";
    if (!out) {
        if (error) *error = "write failed " + path;
        return false;
    }
    return true;
}

bool parse_kv_line(const std::string& line, const std::string& key,
                   std::string& out)
{
    if (line.rfind(key, 0) != 0) return false;
    if (line.size() <= key.size() || line[key.size()] != ' ') return false;
    out = line.substr(key.size() + 1);
    return true;
}

bool load_invite_file(const std::string& path, InviteFile& out, std::string* error)
{
    std::ifstream in(path);
    if (!in) {
        if (error) *error = "cannot open " + path;
        return false;
    }
    std::string line;
    bool header_ok = false;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::string value;
        if (line == "falcon-invite 1") { header_ok = true; continue; }
        if (parse_kv_line(line, "group_id", value))
            out.invite.invite.group_id = value;
        else if (parse_kv_line(line, "other_group_id", value))
            out.other_group_id = value;
        else if (parse_kv_line(line, "code", value))
            out.invite.invite.code = value;
        else if (parse_kv_line(line, "issued_by", value))
            out.invite.invite.issued_by = value;
        else if (parse_kv_line(line, "issuer_public_key", value))
            out.invite.issuer_public_key = value;
        else if (parse_kv_line(line, "created_at", value))
            out.invite.invite.created_at = std::atoll(value.c_str());
        else if (parse_kv_line(line, "expires_at", value))
            out.invite.invite.expires_at = std::atoll(value.c_str());
        else if (parse_kv_line(line, "signature", value))
            out.invite.signature = value;
        // 未知行忽略（文件向前兼容）
    }
    if (!header_ok || out.invite.invite.group_id.empty() ||
        out.invite.invite.code.empty() || out.invite.invite.issued_by.empty() ||
        out.invite.issuer_public_key.empty() || out.invite.signature.empty()) {
        if (error) *error = "invite file incomplete " + path;
        return false;
    }
    return true;
}

/* ---- 加入侧剧本共械 ---- */

struct AckBox {
    std::mutex mutex;
    std::condition_variable cv;
    InviteJoinAck ack;
    int count = 0;
};

void record_ack(AckBox& box, const InviteJoinAck& ack)
{
    std::lock_guard<std::mutex> lock(box.mutex);
    box.ack = ack;
    ++box.count;
    box.cv.notify_all();
}

/// 有界等一枚指定错误码的 ack（中间到达的其他 ack 记入日志不拦截）
bool wait_ack(AckBox& box, InviteJoinError expected, int timeout_ms,
              InviteJoinAck& seen)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    std::unique_lock<std::mutex> lock(box.mutex);
    while (true) {
        if (box.count > 0 && box.ack.error == expected) {
            seen = box.ack;
            return true;
        }
        if (std::chrono::steady_clock::now() >= deadline) return false;
        box.cv.wait_until(lock, deadline);
    }
}

bool make_join_request(const SignedGroupInvite& invite,
                       const std::array<uint8_t, 32>& joiner_secret,
                       const std::string& joiner_id,
                       const std::string& joiner_name,
                       InviteJoinRequest& out)
{
    const std::string message =
        falcon::net::invite_join_proof_message(invite, joiner_id, joiner_name);
    const std::vector<uint8_t> bytes(message.begin(), message.end());
    if (!falcon::net::ed25519_sign(joiner_secret, bytes, out.proof)) return false;
    out.invite = invite;
    out.joining_device_id = joiner_id;
    out.joining_name = joiner_name;
    return true;
}

bool wait_converged(DeviceGroupStore& groups, const std::string& group_id,
                    std::int64_t version, std::size_t min_members,
                    int timeout_ms, DeviceGroupState& state)
{
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        if (groups.snapshot(group_id, state) && state.version >= version &&
            state.members.size() >= min_members) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    groups.snapshot(group_id, state);
    return false;
}

struct FaceTally {
    int ok = 0;
    int fail = 0;
    void record(const char* name, bool passed, const std::string& detail)
    {
        std::cout << "FACE " << name << (passed ? " ok" : " fail")
                  << (detail.empty() ? "" : " " + detail) << std::endl;
        ++(passed ? ok : fail);
    }
};

int run_joiner(const std::string& key_path, const std::string& relay_host,
               int relay_port, const std::string& token,
               const std::string& peer_swarm, const std::string& script,
               const std::string& invite_path, const std::string& joiner_name,
               int watch_ms, const std::vector<std::string>& watch_devices)
{
    std::string key_error;
    SwarmKeyMaterial key = load_or_create_swarm_key(key_path, &key_error);
    if (!key.valid()) {
        std::cout << "OPEN-FAIL act=0 err=key: " << key_error << std::endl;
        return 3;
    }
    DeviceIdentity identity;
    std::array<uint8_t, 32> seed{};
    std::copy(key.private_seed.begin(), key.private_seed.end(), seed.begin());
    if (!falcon::net::ed25519_keypair_from_seed(seed, identity)) {
        std::cout << "OPEN-FAIL act=0 err=identity" << std::endl;
        return 3;
    }
    const std::string device_id = to_hex(identity.public_key);
    std::cout << "NODE " << key.node_id << std::endl;
    std::cout << "DEVICE " << device_id << std::endl;

    // rdv 注册 + 心跳（relay 的 is_registered 门：未注册节点 IDENT 即拒）
    SwarmClientConfig rdv_cfg;
    rdv_cfg.host = relay_host;
    rdv_cfg.port = relay_port;
    rdv_cfg.server_token = token;
    rdv_cfg.key_file = key_path;
    SwarmClient rdv_client(rdv_cfg, key);
    std::string rdv_error;
    if (!rdv_client.start(&rdv_error)) {
        std::cout << "OPEN-FAIL act=0 err=rdv: " << rdv_error << std::endl;
        return 3;
    }

    InviteFile file;
    std::string file_error;
    if (!load_invite_file(invite_path, file, &file_error)) {
        std::cout << "OPEN-FAIL act=0 err=invite: " << file_error << std::endl;
        return 3;
    }
    const std::string host_device = file.invite.invite.issued_by;
    std::cout << "INVITE-LOADED group=" << file.invite.invite.group_id
              << " code=" << file.invite.invite.code
              << " issuer=" << host_device << std::endl;

    DeviceGroupStore groups;
    GroupChangeBroadcaster broadcaster(groups);
    GroupChangeApplier applier(groups);
    DevicePermissionStore perms;
    PermissionChangeBroadcaster perm_broadcaster(perms);
    PermissionChangeApplier perm_applier(perms);

    AckBox acks;
    DeviceChannelConfig config;
    config.connect_timeout_ms = 15000;
    config.message_timeout_ms = 2000;

    RelaySignalingChannel signaling(
        RelaySignalingConfig{peer_swarm, 200, 600},
        [&] { return make_relay_client(relay_host, relay_port, token, key); });
    DeviceChannelSession channel(false, config);
    if (!wait_signaling_ready(signaling, 10000)) {
        std::cout << "OPEN-FAIL act=0 err=signaling-ready attempts="
                  << signaling.connect_attempts() << std::endl;
        return 3;
    }
    if (!channel.open(signaling)) {
        std::cout << "OPEN-FAIL act=0 err="
                  << static_cast<int>(channel.error()) << std::endl;
        return 3;
    }
    std::cout << "OPEN-OK act=0" << std::endl;

    SyncChannelMux mux;  // 声明于通道之后：析构序 mux → channel → signaling
    mux.bind_group(broadcaster, applier);
    mux.bind_permissions(perm_broadcaster, perm_applier);
    mux.bind_invite_acks([&](const InviteJoinAck& ack, const std::string&) {
        record_ack(acks, ack);
        std::cout << "ACK error=" << error_name(ack.error)
                  << " group=" << ack.group_id
                  << " version=" << ack.version << std::endl;
    });
    if (!mux.attach(host_device, channel)) {
        std::cout << "OPEN-FAIL act=0 err=attach" << std::endl;
        return 3;
    }

    FaceTally tally;
    InviteJoinRequest request;
    if (!make_join_request(file.invite, identity.secret_key, device_id,
                           joiner_name, request)) {
        std::cout << "JOINER-DONE rc=3" << std::endl;
        return 3;
    }

    if (script == "join" || script == "honest" || script == "join-watch") {
        const std::string group_id = file.invite.invite.group_id;
        const bool sent = mux.send_invite_join(host_device, request);
        tally.record("send", sent, "");
        InviteJoinAck seen;
        if (sent && wait_ack(acks, InviteJoinError::kNone, 15000, seen)) {
            std::ostringstream detail;
            detail << "version=" << seen.version;
            tally.record("ack-join", seen.group_id == group_id, detail.str());
            DeviceGroupState state;
            const bool converged =
                wait_converged(groups, group_id, seen.version, 2, 15000, state);
            std::ostringstream conv;
            conv << "version=" << state.version
                 << " members=" << state.members.size();
            tally.record("converged", converged &&
                                          state.version >= seen.version &&
                                          state.members.size() >= 2,
                         conv.str());
            bool in_group = false;
            for (const auto& member : state.members)
                if (member.device_id == device_id) in_group = true;
            tally.record("member", converged && in_group, "");
            DeviceGroupState other;
            const bool isolated = !groups.snapshot(file.other_group_id, other);
            std::cout << "ISOLATION "
                      << (isolated ? "ok" : "fail other=" + file.other_group_id)
                      << std::endl;
            tally.record("isolation", isolated, "");
        } else {
            tally.record("ack-join", false, "no kNone ack in 15s");
        }
    }

    if (script == "join") {
        // 重放：原样重发 → 重入拒绝
        if (mux.send_invite_join(host_device, request)) {
            InviteJoinAck seen;
            tally.record("replay-rejected",
                         wait_ack(acks, InviteJoinError::kAlreadyMember, 15000,
                                  seen),
                         "");
        } else {
            tally.record("replay-rejected", false, "send failed");
        }
        // 伪证：证明文签名位翻转 → kBadKey（不烧码由后续 honest 脸反证）
        InviteJoinRequest forged = request;
        forged.proof[0] ^= 0x01;
        if (mux.send_invite_join(host_device, forged)) {
            InviteJoinAck seen;
            tally.record("forged-rejected",
                         wait_ack(acks, InviteJoinError::kBadKey, 15000, seen),
                         "");
        } else {
            tally.record("forged-rejected", false, "send failed");
        }
    }

    if (script == "join-watch" || script == "watch") {
        // 在线观测窗：轮询快照版本跃迁（push 到达与去重后的稳定面——
        // 版本单调且每版本恰记一行；重复投递不产生新行/回退）。
        // 授权面同窗轮询：PERM-CHANGE-SEEN 记版本跃迁 + watch_devices
        // 的 check 门态（允许→拒绝翻转 = 撤销在能力门的执行面）
        const std::string group_id = file.invite.invite.group_id;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::milliseconds(watch_ms);
        std::int64_t last = -1;
        std::int64_t last_perm = -1;
        DeviceGroupState state;
        const auto gate_line = [&perms,
                                &watch_devices](const char* tag,
                                                std::int64_t version,
                                                std::size_t grants) {
            std::cout << tag << " version=" << version
                      << " grants=" << grants;
            for (const std::string& d : watch_devices) {
                std::cout << " check_" << d << "="
                          << (perms.check(d, DeviceCapability::kSync)
                                  ? "allow"
                                  : "deny");
            }
            std::cout << std::endl;
        };
        while (std::chrono::steady_clock::now() < deadline) {
            if (groups.snapshot(group_id, state) && state.version != last) {
                last = state.version;
                std::cout << "CHANGE-SEEN version=" << state.version
                          << " members=" << state.members.size() << std::endl;
            }
            const DevicePermissionStore::Snapshot ps = perms.snapshot();
            if (ps.version != last_perm) {
                last_perm = ps.version;
                gate_line("PERM-CHANGE-SEEN", ps.version, ps.grants.size());
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        if (groups.snapshot(group_id, state)) {
            std::cout << "FINAL-SNAPSHOT version=" << state.version
                      << " members=" << state.members.size() << std::endl;
        } else {
            std::cout << "FINAL-SNAPSHOT version=0 members=0" << std::endl;
        }
        const DevicePermissionStore::Snapshot pf = perms.snapshot();
        gate_line("FINAL-PERM", pf.version, pf.grants.size());
    }

    if (script == "reuse") {
        // 已烧码复用（bob 消费过同一份邀请）→ kUsed
        if (mux.send_invite_join(host_device, request)) {
            InviteJoinAck seen;
            tally.record("reuse-rejected",
                         wait_ack(acks, InviteJoinError::kUsed, 15000, seen),
                         "");
        } else {
            tally.record("reuse-rejected", false, "send failed");
        }
        // 无效邀请：签名篡改一位 → 签发者验签失败 kBadSignature
        //（kBadKey 专指加入设备占有性证明失败，两码不同层）
        InviteFile tampered = file;
        if (!tampered.invite.signature.empty()) {
            tampered.invite.signature[0] =
                tampered.invite.signature[0] == 'a' ? 'b' : 'a';
            InviteJoinRequest bad;
            if (make_join_request(tampered.invite, identity.secret_key,
                                  device_id, joiner_name, bad) &&
                mux.send_invite_join(host_device, bad)) {
                InviteJoinAck seen;
                tally.record("tampered-rejected",
                             wait_ack(acks, InviteJoinError::kBadSignature,
                                      15000, seen),
                             "");
            } else {
                tally.record("tampered-rejected", false, "send failed");
            }
        } else {
            tally.record("tampered-rejected", false, "no signature");
        }
    }

    std::cout << "JOINER-DONE rc=" << (tally.fail == 0 ? 0 : 4) << std::endl;
    return tally.fail == 0 ? 0 : 4;
}

/* ---- 主持成员侧 ---- */

/// 一幕：对端两层身份 + 可选宿主动作（挂链后执行；remove= 目标设备，
/// 变更广播两遍——第二遍供在线对端版本门去重面）
struct ActEntry {
    std::string peer_swarm;
    std::string peer_device;
    std::string remove_target;  // 空 = 无动作
    std::string perm_peer;      // 授权动作目标设备（空 = 无授权动作）
    bool perm_grant = false;    // true=grant / false=revoke
};

int run_host(const std::string& key_path, const std::string& relay_host,
             int relay_port, const std::string& token,
             const std::string& group_name, const std::string& other_name,
             const std::vector<ActEntry>& acts,
             const std::string& invite1_path, const std::string& invite2_path,
             int act_hold_ms, int pre_action_ms, int start_delay_ms)
{
    std::string key_error;
    SwarmKeyMaterial key = load_or_create_swarm_key(key_path, &key_error);
    if (!key.valid()) {
        std::cout << "OPEN-FAIL act=0 err=key: " << key_error << std::endl;
        return 3;
    }
    DeviceIdentity identity;
    std::array<uint8_t, 32> seed{};
    std::copy(key.private_seed.begin(), key.private_seed.end(), seed.begin());
    if (!falcon::net::ed25519_keypair_from_seed(seed, identity)) {
        std::cout << "OPEN-FAIL act=0 err=identity" << std::endl;
        return 3;
    }
    const std::string host_device = to_hex(identity.public_key);
    std::cout << "NODE " << key.node_id << std::endl;
    std::cout << "DEVICE " << host_device << std::endl;

    // rdv 注册 + 心跳（relay 的 is_registered 门：未注册节点 IDENT 即拒）
    SwarmClientConfig rdv_cfg;
    rdv_cfg.host = relay_host;
    rdv_cfg.port = relay_port;
    rdv_cfg.server_token = token;
    rdv_cfg.key_file = key_path;
    SwarmClient rdv_client(rdv_cfg, key);
    std::string rdv_error;
    if (!rdv_client.start(&rdv_error)) {
        std::cout << "OPEN-FAIL act=0 err=rdv: " << rdv_error << std::endl;
        return 3;
    }

    DeviceGroupStore groups;
    GroupInviteLedger ledger(groups);
    GroupChangeBroadcaster broadcaster(groups);
    GroupChangeApplier applier(groups);
    DevicePermissionStore perms;
    PermissionChangeBroadcaster perm_broadcaster(perms);
    PermissionChangeApplier perm_applier(perms);

    const DeviceGroupState created = groups.create_group(group_name, host_device, "host");
    const DeviceGroupState other =
        groups.create_group(other_name, host_device, "host");
    const std::string group_id = created.group_id;
    const std::string other_id = other.group_id;
    std::cout << "CREATED group=" << group_id << " other=" << other_id
              << std::endl;

    InviteFile file1;
    file1.invite = ledger.issue_invite(group_id, host_device, identity.secret_key, 3600).invite;
    file1.other_group_id = other_id;
    InviteFile file2;
    file2.invite = ledger.issue_invite(group_id, host_device, identity.secret_key, 3600).invite;
    file2.other_group_id = other_id;
    std::string io_error;
    if (!write_invite_file(invite1_path, file1.invite, other_id, &io_error) ||
        !write_invite_file(invite2_path, file2.invite, other_id, &io_error)) {
        std::cout << "OPEN-FAIL act=0 err=invite-write: " << io_error
                  << std::endl;
        return 3;
    }
    std::cout << "INVITE-WRITTEN " << invite1_path << " group=" << group_id
              << std::endl;
    std::cout << "INVITE-WRITTEN " << invite2_path << " group=" << group_id
              << std::endl;

    hold_window(start_delay_ms);  // 编排方带外送达邀请文件的窗

    int face_fail = 0;
    for (std::size_t i = 0; i < acts.size(); ++i) {
        const std::string& peer_swarm = acts[i].peer_swarm;
        const std::string& peer_device = acts[i].peer_device;
        std::cout << "ACT " << (i + 1) << " peer-swarm=" << peer_swarm
                  << " peer-device=" << peer_device << std::endl;

        DeviceChannelConfig config;
        config.connect_timeout_ms = 15000;
        config.message_timeout_ms = 2000;

        RelaySignalingChannel signaling(
            RelaySignalingConfig{peer_swarm, 200, 600},
            [&] { return make_relay_client(relay_host, relay_port, token, key); });
        DeviceChannelSession channel(true, config);
        SyncChannelMux mux;  // 析构序 mux → channel → signaling
        bool opened = wait_signaling_ready(signaling, 10000) &&
                      channel.open(signaling);
        if (opened) {
            std::cout << "OPEN-OK act=" << (i + 1) << std::endl;
            mux.bind_group(broadcaster, applier);
            mux.bind_permissions(perm_broadcaster, perm_applier);
            mux.bind_invites([&](const InviteJoinRequest& request,
                                 const std::string& from) {
                InviteJoinAck ack;
                ack.group_id = request.invite.invite.group_id;
                if (from != request.joining_device_id) {
                    ack.error = InviteJoinError::kMalformed;
                } else {
                    const InviteJoinResult result = falcon::net::accept_remote_join(
                        ledger, groups, request.invite, host_device,
                        request.joining_device_id, request.proof,
                        request.joining_name);
                    if (!result.ok()) {
                        ack.error = result.error;
                    } else {
                        ack.version = result.change.version;
                        broadcaster.broadcast(result.change);
                    }
                }
                std::cout << "REQUEST act=" << (i + 1) << " from=" << from
                          << " error=" << error_name(ack.error)
                          << " version=" << ack.version << std::endl;
                return ack;
            });
            if (!mux.attach(peer_device, channel)) {
                std::cout << "OPEN-FAIL act=" << (i + 1) << " err=attach"
                          << std::endl;
                ++face_fail;
            } else {
                broadcaster.peer_online(peer_device);
                perm_broadcaster.peer_online(peer_device);
                if (!acts[i].remove_target.empty()) {
                    // 宿主动作（挂链稳定后）：成员移除 + 变更广播两遍
                    //（第二遍 = 重复投递，供在线对端版本门去重面）
                    hold_window(pre_action_ms);
                    try {
                        const GroupChange change = groups.remove_member(
                            group_id, acts[i].remove_target, host_device);
                        broadcaster.broadcast(change);
                        broadcaster.broadcast(change);
                        std::cout << "ACTION act=" << (i + 1)
                                  << " remove=" << acts[i].remove_target
                                  << " version=" << change.version
                                  << " broadcast=x2" << std::endl;
                    } catch (const std::exception& e) {
                        std::cout << "ACTION-FAIL act=" << (i + 1) << " err="
                                  << e.what() << std::endl;
                        ++face_fail;
                    }
                }
                if (!acts[i].perm_peer.empty()) {
                    // 宿主授权动作（挂链稳定后）：授权表本地变更 + 广播
                    // 两遍（第二遍 = 重复投递去重面）；gate 即撤销后该
                    // 设备操作被拒的执行点（能力门 check）
                    hold_window(pre_action_ms);
                    try {
                        const PermissionChange pc =
                            acts[i].perm_grant
                                ? perms.grant(acts[i].perm_peer,
                                              DeviceCapability::kSync,
                                              host_device)
                                : perms.revoke(acts[i].perm_peer,
                                               DeviceCapability::kSync,
                                               host_device);
                        perm_broadcaster.broadcast(pc);
                        perm_broadcaster.broadcast(pc);
                        std::cout << "PERM-ACTION act=" << (i + 1)
                                  << " op="
                                  << (acts[i].perm_grant ? "grant" : "revoke")
                                  << " peer=" << acts[i].perm_peer
                                  << " version=" << pc.version
                                  << " broadcast=x2 gate="
                                  << (perms.check(acts[i].perm_peer,
                                                  DeviceCapability::kSync)
                                          ? "allow"
                                          : "deny")
                                  << std::endl;
                    } catch (const std::exception& e) {
                        std::cout << "PERM-ACTION-FAIL act=" << (i + 1)
                                  << " err=" << e.what() << std::endl;
                        ++face_fail;
                    }
                }
                hold_window(act_hold_ms);
            }
        } else {
            std::cout << "OPEN-FAIL act=" << (i + 1) << " err="
                      << static_cast<int>(channel.error()) << " attempts="
                      << signaling.connect_attempts() << std::endl;
            ++face_fail;
        }
        hold_window(500);  // relay 节点解绑收敛（同节点下一幕重 IDENT）
    }

    DeviceGroupState final_state;
    if (groups.snapshot(group_id, final_state)) {
        std::cout << "FINAL members=" << final_state.members.size()
                  << " version=" << final_state.version << std::endl;
    }
    const DevicePermissionStore::Snapshot hp = perms.snapshot();
    std::cout << "FINAL-PERM version=" << hp.version
              << " grants=" << hp.grants.size();
    for (const auto& act : acts) {
        if (!act.perm_peer.empty()) {
            std::cout << " check_" << act.perm_peer << "="
                      << (perms.check(act.perm_peer, DeviceCapability::kSync)
                              ? "allow"
                              : "deny");
        }
    }
    std::cout << std::endl;
    std::cout << "HOST-DONE" << std::endl;
    return face_fail == 0 ? 0 : 4;
}

} // namespace

int main(int argc, char** argv)
{
    std::string role, key_path, relay_host, token, group_name = "ddc007b-team",
                                     other_name = "ddc007b-other", acts_spec,
                                     invite1_path, invite2_path, peer_swarm,
                                     script, invite_path, joiner_name = "joiner",
                                     watch_device_spec;
    int relay_port = 17800, act_hold_ms = 25000, start_delay_ms = 8000,
        pre_action_ms = 3000, watch_ms = 8000;
    bool show_id = false;

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        const auto next = [&]() -> std::string {
            return i + 1 < argc ? argv[++i] : "";
        };
        if (arg == "--role") role = next();
        else if (arg == "--key") key_path = next();
        else if (arg == "--show-id") show_id = true;
        else if (arg == "--relay-host") relay_host = next();
        else if (arg == "--relay-port") relay_port = std::atoi(next().c_str());
        else if (arg == "--token") token = next();
        else if (arg == "--group") group_name = next();
        else if (arg == "--other-group") other_name = next();
        else if (arg == "--acts") acts_spec = next();
        else if (arg == "--invite-out") invite1_path = next();
        else if (arg == "--invite-out2") invite2_path = next();
        else if (arg == "--act-hold-ms") act_hold_ms = std::atoi(next().c_str());
        else if (arg == "--start-delay-ms") start_delay_ms = std::atoi(next().c_str());
        else if (arg == "--pre-action-ms") pre_action_ms = std::atoi(next().c_str());
        else if (arg == "--watch-ms") watch_ms = std::atoi(next().c_str());
        else if (arg == "--peer-swarm") peer_swarm = next();
        else if (arg == "--script") script = next();
        else if (arg == "--invite-file") invite_path = next();
        else if (arg == "--watch-device") watch_device_spec = next();
        else if (arg == "--name") joiner_name = next();
        else if (arg == "--help" || arg == "-h") {
            std::cout
                << "usage: falcon-invite-driver --role host|joiner [options]\n"
                << "  host:   --key --relay-host --relay-port --token --group\n"
                << "          --other-group\n"
                << "          --acts swarm:device[:remove=DEV|grant=DEV|revoke=DEV][,...]\n"
                << "          --invite-out p1 --invite-out2 p2 [--act-hold-ms]\n"
                << "          [--start-delay-ms]\n"
                << "  joiner: --key --relay-host --relay-port --token\n"
                << "          --peer-swarm <host-swarm-id>\n"
                << "          --script join|reuse|honest|join-watch|watch\n"
                << "          --invite-file <path> [--name <display>] [--watch-ms]\n"
                << "          [--watch-device DEV[,DEV...]]\n";
            return 0;
        }
    }
    if (show_id && !key_path.empty()) {
        // 编排面：生成（或读取）身份并打印两层 id 后即退——供 --acts
        // 等需要在启动前知道对端 id 的编排脚本预取
        std::string key_error;
        SwarmKeyMaterial key = load_or_create_swarm_key(key_path, &key_error);
        if (!key.valid()) {
            std::cout << "key error: " << key_error << std::endl;
            return 3;
        }
        DeviceIdentity identity;
        std::array<uint8_t, 32> seed{};
        std::copy(key.private_seed.begin(), key.private_seed.end(),
                  seed.begin());
        if (!falcon::net::ed25519_keypair_from_seed(seed, identity)) {
            std::cout << "identity error" << std::endl;
            return 3;
        }
        std::cout << "NODE " << key.node_id << std::endl;
        std::cout << "DEVICE " << to_hex(identity.public_key) << std::endl;
        return 0;
    }
    if (role.empty() || key_path.empty() || relay_host.empty() ||
        token.empty()) {
        std::cout << "usage: falcon-invite-driver --role host|joiner [--help]"
                  << std::endl;
        return 2;
    }

    if (role == "host") {
        if (acts_spec.empty() || invite1_path.empty() || invite2_path.empty()) {
            std::cout << "host requires --acts --invite-out --invite-out2"
                      << std::endl;
            return 2;
        }
        std::vector<ActEntry> acts;
        std::stringstream ss(acts_spec);
        std::string item;
        while (std::getline(ss, item, ',')) {
            // 幕条目：swarm:device[:remove=TARGET_DEVICE]（动作可省）
            const auto c1 = item.find(':');
            if (c1 == std::string::npos) {
                std::cout << "bad act entry: " << item << std::endl;
                return 2;
            }
            ActEntry entry;
            entry.peer_swarm = item.substr(0, c1);
            const std::string rest = item.substr(c1 + 1);
            const auto c2 = rest.find(':');
            if (c2 == std::string::npos) {
                entry.peer_device = rest;
            } else {
                entry.peer_device = rest.substr(0, c2);
                const std::string action = rest.substr(c2 + 1);
                // 动作段：remove=DEV（成员移除）/ grant=DEV（授权）/
                // revoke=DEV（撤权）
                if (action.rfind("remove=", 0) == 0) {
                    entry.remove_target = action.substr(7);
                } else if (action.rfind("grant=", 0) == 0) {
                    entry.perm_peer = action.substr(6);
                    entry.perm_grant = true;
                } else if (action.rfind("revoke=", 0) == 0) {
                    entry.perm_peer = action.substr(7);
                    entry.perm_grant = false;
                } else {
                    std::cout << "bad act action: " << action << std::endl;
                    return 2;
                }
            }
            acts.push_back(entry);
        }
        return run_host(key_path, relay_host, relay_port, token, group_name,
                        other_name, acts, invite1_path, invite2_path,
                        act_hold_ms, pre_action_ms, start_delay_ms);
    }
    if (role == "joiner") {
        if (peer_swarm.empty() || script.empty() || invite_path.empty()) {
            std::cout << "joiner requires --peer-swarm --script --invite-file"
                      << std::endl;
            return 2;
        }
        if (script != "join" && script != "reuse" && script != "honest" &&
            script != "join-watch" && script != "watch") {
            std::cout << "script must be join|reuse|honest|join-watch|watch"
                      << std::endl;
            return 2;
        }
        std::vector<std::string> watch_devices;
        if (!watch_device_spec.empty()) {
            std::stringstream wss(watch_device_spec);
            std::string dev;
            while (std::getline(wss, dev, ',')) {
                if (!dev.empty()) watch_devices.push_back(dev);
            }
        }
        return run_joiner(key_path, relay_host, relay_port, token, peer_swarm,
                          script, invite_path, joiner_name, watch_ms,
                          watch_devices);
    }
    std::cout << "unknown role: " << role << std::endl;
    return 2;
}
