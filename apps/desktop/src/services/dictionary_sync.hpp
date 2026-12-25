/**
 * @file dictionary_sync.hpp
 * @brief 个人词库同步（UI-SYNC-003）：DICTSYNC(0x0B) 快照（含墓碑）+
 *        条目级 t 胜合并——删除以墓碑过线，两端最终一致。
 *
 * 真值在 LocalStore（dictionary_entries，删除保留行）；开关 = LocalStore
 * sync.dictionary 实时读（双向门）；通道 = TransferTransport 缝（真跨机
 * 走 DDC 链，推送节奏归 host）。设计文档：device-transfer.md 4g。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#pragma once

#include <QByteArray>
#include <QList>
#include <QObject>
#include <QString>

#include <functional>

#include "services/file_transfer.hpp"
#include "services/local_store.hpp"

namespace falcon::desktop {

/** 单帧词条数上限 */
inline constexpr int kDictSyncMaxEntries = 500;

/** 组 DICTSYNC 帧：空词剔除、超上限截断（先到先留）、无条目返回空 */
QByteArray make_dict_sync_frame(const QString& device,
                                const QVector<DictionaryEntry>& entries);

/** 拆 DICTSYNC 帧；形状非法（无 device / 空条目 / 裸载荷）返回 false */
bool parse_dict_sync_frame(const QByteArray& frame, QString& device,
                           QVector<DictionaryEntry>& entries);

/** 纯合并：键 = 词；条目级 updated_at 严格新者胜（并列保留本地行，
 *  不振荡）；幂等无重复。store 原位更新（保持既有相对顺序）。 */
void merge_dictionary_entries(QVector<DictionaryEntry>& store,
                              const QVector<DictionaryEntry>& incoming);

// ============================================================
// 服务：出向快照 push + 入向 merge（开关双向门）
// ============================================================

class DictionarySyncService : public QObject
{
    Q_OBJECT
public:
    explicit DictionarySyncService(QObject* parent = nullptr);

    /** 绑定对端通道（生命周期归调用方）；重复 bind 换线 */
    void bind(TransferTransport* transport);
    void unbind();
    bool bound() const { return transport_ != nullptr; }

    /** 开关实时读 LocalStore sync.dictionary——页面开关一落盘即生效 */
    bool enabled() const;

    /** Group-permission authorizer for inbound frames (todo UI-SOC-004).
     *  The host wires it to the shared-group `dictionary` permission check so
     *  a peer without the grant cannot merge entries. Unset keeps the
     *  historical behavior (local toggle only); called on the frame path. */
    using MergeAuthorizer = std::function<bool(const QString& peer_device)>;
    void set_merge_authorizer(MergeAuthorizer authorizer);

public slots:
    /** 推送本机词库快照（真值读 LocalStore；开关关 = 不发） */
    void push_snapshot(const QString& device);

signals:
    /** 入向合并完成（applied = 传入条数）——UI 可刷新 */
    void merged(int applied);
    /** An inbound frame was refused by the group-permission authorizer. */
    void merge_rejected(const QString& device);

private:
    void on_frame(const QByteArray& frame);

    TransferTransport* transport_ = nullptr;
    MergeAuthorizer authorizer_;
};

} // namespace falcon::desktop
