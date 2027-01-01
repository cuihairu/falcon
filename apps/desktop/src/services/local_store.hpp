/**
 * @file local_store.hpp
 * @brief 本地数据服务：账号 / 好友 / 分享组 / 配对设备 / NAS 节点 / 分享记录
 *
 * 这些能力属于产品「后续阶段」，daemon 当前无对应 RPC。本服务把域数据落到
 * 本机（QStandardPaths::AppConfigLocation/local_store.json，QSaveFile 原子写），
 * 提供完整的 CRUD，使界面不再是硬编码假数据，而是真实可读可写、重启仍在。
 *
 * 说明：配对码 / 传送码的生成与校验也在本机闭环，用于单机演示完整流程；
 * 真正的跨设备中继需后端，UI 会明确标注这一边界，不冒充联网能力。
 *
 * @author Falcon Team
 * @date 2026-11-27
 */

#pragma once

#include <QJsonArray>
#include <QJsonObject>
#include <QMutex>
#include <QString>
#include <QStringList>
#include <QVector>

#include "services/lan_resource_policy.hpp"

#include <cstdint>

namespace falcon::desktop {

/** 本地账号资料 */
struct LocalProfile {
    QString id;
    QString nickname;
    QString phone;
    bool logged_in = false;
    qint64 updated_at = 0;
};

/** 六项跨设备同步开关 */
struct SyncSettings {
    // UIP-037: defaults aligned with prototype (download history on by default; clipboard/dictionary/phrases off)
    bool clipboard = false;
    bool dictionary = false;
    bool phrases = false;
    bool download_history = true;
    bool task_handoff = true;
    bool airdrop = true;
    /// 好友消息（ui-next：端到端同步、不经过服务器，默认关）
    bool friend_messages = false;
};

/** 已配对设备 */
struct PairedDevice {
    QString id;
    QString name;
    QString platform;
    QString code;
    qint64 paired_at = 0;
    bool online = true;
};

/** NAS / 路由节点 */
struct NasNode {
    QString id;
    QString name;
    QString protocol;
    QString endpoint;
    QString access_key;
    QString secret_key;
    QString region;
    QString bucket;
    QStringList capabilities;
    bool online = false;
    qint64 added_at = 0;
};

/** 好友 */
struct Friend {
    QString id;
    QString name;
    int device_count = 0;
    QString note;
    qint64 added_at = 0;
};

/** 好友请求 */
struct FriendRequest {
    QString id;
    QString name;
    QString message;
    qint64 created_at = 0;
};

/** 分享组 */
struct ShareGroup {
    QString id;
    QString name;
    QStringList members;
    int device_count = 0;
    bool active = true;
    qint64 created_at = 0;
};

/** 分享 / 传送记录 */
struct ShareRecord {
    QString id;
    QString content;
    QString target;
    QString method;
    QString status;
    QString size;
    qint64 created_at = 0;
};

/** 分享记录状态机读键（UI-SEND-006）：存储/判别用 canonical 键，
 *  显示经 share_status_label 映射；旧记录自由文本原样透传 */
namespace share_status {
inline const char* const kSending = "sending";      ///< 发送中
inline const char* const kCompleted = "completed";  ///< 已完成
inline const char* const kCanceled = "canceled";    ///< 已取消
inline const char* const kFailed = "failed";        ///< 失败
}  // namespace share_status

/** canonical 状态键 → 显示标签；未知串原样返回（兼容旧记录自由文本） */
QString share_status_label(const QString& status);

/** 跨设备可见的下载记录（UI-SYNC-002）：展示字段，state 机读透传不解释；
 *  合并键 = (task_id, device)，updated_at 为合并时钟（新者胜） */
struct SyncedDownloadRecord
{
    QString task_id;
    QString device;
    QString name;
    QString state;
    qint64 updated_at = 0;
};

/** 个人词库条目（UI-SYNC-003）：删除保留行（墓碑 present=false）——
 *  无墓碑的集合并集会让已删词在下次合并时复活；updated_at 条目级时钟 */
struct DictionaryEntry
{
    QString word;
    bool present = true;
    qint64 updated_at = 0;
};

/** 常用语条目（UI-SYNC-004）：id 跨修改稳定（修改=同 id 新文本新时钟），
 *  删除保留墓碑行；合并键 = id，条目级 updated_at 新者胜 */
struct PhraseEntry
{
    QString id;
    QString text;
    bool present = true;
    qint64 updated_at = 0;
};

/** 一次性码（本地闭环） */
struct PairingCode {
    QString code;
    QString purpose;
    qint64 expires_at = 0;
};

/** 一次性会话（UI-SEND-002）：码连上即作废，只留「发生过」的连接记录，
 *  绝不写入好友 / 配对设备表 */
struct OneTimeSession {
    QString id;
    QString peer_label;
    qint64 created_at = 0;
};

/** epoch 秒 → 本地化显示串；0 返回「—」 */
QString format_timestamp(qint64 epoch_seconds);

/** 生成带前缀的短 id（时间 + 随机数，碰撞概率可忽略） */
QString make_id(const QString& prefix);

/**
 * @brief 单例本地存储。所有 public 方法线程安全（内部互斥锁）。
 */
class LocalStore
{
public:
    /// Screenshots and tests supply a private directory on first use. XDG_CONFIG_HOME
    /// alone does not isolate AppConfigLocation on Windows or macOS.
    static LocalStore& instance(const QString& initial_directory = {});

    LocalStore(const LocalStore&) = delete;
    LocalStore& operator=(const LocalStore&) = delete;

    // ---- 账号 ----
    LocalProfile profile() const;
    void save_profile(const LocalProfile& profile);
    bool login(const QString& phone, const QString& code);
    void logout();

    // ---- 同步开关 ----
    SyncSettings sync_settings() const;
    void set_sync_enabled(const QString& key, bool enabled);

    // ---- 配对设备 ----
    QVector<PairedDevice> paired_devices() const;
    bool add_paired_device(const PairedDevice& device);
    bool remove_paired_device(const QString& id);

    // ---- NAS 节点 ----
    QVector<NasNode> nas_nodes() const;
    bool add_nas_node(const NasNode& node);
    bool remove_nas_node(const QString& id);

    // ---- 好友 ----
    QVector<Friend> friends() const;
    bool add_friend(const Friend& friend_item);
    bool remove_friend(const QString& id);

    // ---- 好友请求 ----
    QVector<FriendRequest> friend_requests() const;
    bool add_friend_request(const FriendRequest& request);
    bool resolve_friend_request(const QString& id, bool accept);

    // ---- 分享组 ----
    QVector<ShareGroup> share_groups() const;
    bool add_share_group(const ShareGroup& group);
    bool remove_share_group(const QString& id);

    // ---- 分享记录 ----
    QVector<ShareRecord> share_records() const;
    /** 落一条记录。守卫（UI-SEND-006）：content/target/method 任一字段
     *  等于在效一次性码（数字规范形）即拒存——分享记录绝不存码。
     *  record.id 为空则自动生成，非空则保留（引擎事件回写状态用）。 */
    bool add_share_record(const ShareRecord& record);
    /** 按记录 id 回写状态（传输事件驱动：sending→completed/failed/canceled） */
    bool update_share_record_status(const QString& record_id,
                                    const QString& status);
    bool clear_share_records();

    // ---- 局域网资源（LAN-005）----
    /** 完整资源公告（含未发布/已撤权记录），可见性判定在 lan_resource_policy。 */
    QVector<LanResource> lan_resources() const;
    /** 新增或按 id 覆盖一条资源公告；id 为空时生成。 */
    bool upsert_lan_resource(const LanResource& resource);
    /** 撤权保留墓碑：旧公告不得在后续刷新中重新出现。 */
    bool revoke_lan_resource(const QString& id);

    // ---- 一次性码 ----
    /** 生成 6 位码（xxx xxx 形式），ttl 秒后失效 */
    QString issue_code(const QString& purpose, int ttl_seconds = 120);
    /** 校验码是否有效且未过期；purpose 非空时同时匹配用途 */
    bool verify_code(const QString& code, const QString& purpose = QString()) const;
    /** 校验并作废（配对成功后调用） */
    bool consume_code(const QString& code, const QString& purpose = QString());

    // ---- 一次性会话（UI-SEND-002）----
    QVector<OneTimeSession> one_time_sessions() const;
    /** 用对方一次性码接通会话：码须为 session 用途且未过期，成功即作废
     *  （一码一次）；绝不写 friends / paired_devices。失败返回 false。 */
    bool connect_one_time_session(const QString& code, const QString& peer_label);

    // ---- 跨设备下载记录（UI-SYNC-002）----
    /** 存储原样存取——「无重复」不变式在 merge_synced_downloads（引擎层） */
    QVector<SyncedDownloadRecord> synced_downloads() const;
    void save_synced_downloads(const QVector<SyncedDownloadRecord>& records);

    // ---- 个人词库（UI-SYNC-003）----
    /** 全量条目（含墓碑）——合并面；词面判定修剪非空、≤64 字符 */
    QVector<DictionaryEntry> dictionary_entries() const;
    /** 仅在册词条（present=true 的词） */
    QStringList dictionary_words() const;
    /** 新增/复活词条（已在册返回 false）；修剪后空或 >64 字符拒绝 */
    bool add_dictionary_word(const QString& word);
    /** 删除词条（墓碑；本就不在册返回 false） */
    bool remove_dictionary_word(const QString& word);
    /** 合并结果原样落盘（不变式在 merge_dictionary_entries，引擎层） */
    void save_dictionary_entries(const QVector<DictionaryEntry>& entries);

    // ---- 常用语（UI-SYNC-004）----
    /** 全量条目（含墓碑）——合并面 */
    QVector<PhraseEntry> phrase_entries() const;
    /** 在册短语（present=true 的文本，按存储序） */
    QStringList phrases() const;
    /** 新增短语：返回生成 id（修剪非空、≤256 字符，否则返回空） */
    QString add_phrase(const QString& text);
    /** 修改短语（同 id 新文本；不存在或已删返回 false） */
    bool modify_phrase(const QString& id, const QString& text);
    /** 删除短语（墓碑保留行；本就不在册返回 false） */
    bool remove_phrase(const QString& id);
    /** 合并结果原样落盘（不变式在 merge_phrase_entries，引擎层） */
    void save_phrase_entries(const QVector<PhraseEntry>& entries);

    QString file_path() const { return file_path_; }

private:
    explicit LocalStore(const QString& initial_directory);

    void load();
    void save() const;
    QJsonArray read_array(const QString& key) const;
    void write_array(const QString& key, const QJsonArray& array);

    QString file_path_;
    QJsonObject root_;
    mutable QMutex mutex_;
};

} // namespace falcon::desktop
