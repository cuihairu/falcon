/**
 * @file task_history_sync.hpp
 * @brief 跨设备下载记录同步（UI-SYNC-002）：TASKSYNC(0x0A) 帧推送 +
 *        (task_id, device) 键合并（新者胜、幂等、无重复）。
 *
 * 开关 = LocalStore sync.download_history 单一事实源实时读（双向门）。
 * 通道 = TransferTransport 缝（真跨机走 DDC 链，推送节奏归 host）。
 * 状态串为机读透传（展示映射在应用侧）；帧内只带展示字段，无密钥。
 * 设计文档：docs/design/device-transfer.md 4f。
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

/** 单帧记录数上限 */
inline constexpr int kTaskSyncMaxRecords = 200;

/** 组 TASKSYNC 帧：空 id 记录剔除、超上限截断（先到先留）、无记录返回空 */
QByteArray make_task_sync_frame(const QString& device,
                                const QList<SyncedDownloadRecord>& records);

/** 拆 TASKSYNC 帧；形状非法返回 false（device 空 / records 非数组也算） */
bool parse_task_sync_frame(const QByteArray& frame, QString& device,
                           QList<SyncedDownloadRecord>& records);

/** 纯合并：键 (task_id, device)——同键 updated_at 新者胜；幂等无重复。
 *  store 原位更新（保持既有相对顺序，新记录按传入序追加在尾）。 */
void merge_synced_downloads(QList<SyncedDownloadRecord>& store,
                            const QList<SyncedDownloadRecord>& incoming);

// ============================================================
// 服务：出向 push + 入向 merge（开关双向门）
// ============================================================

class DownloadHistorySyncService : public QObject
{
    Q_OBJECT
public:
    explicit DownloadHistorySyncService(QObject* parent = nullptr);

    /** 绑定对端通道（生命周期归调用方）；重复 bind 换线 */
    void bind(TransferTransport* transport);
    void unbind();
    bool bound() const { return transport_ != nullptr; }

    /** 开关实时读 LocalStore sync.download_history——页面开关一落盘即生效 */
    bool enabled() const;

    /** Group-permission authorizer for inbound frames (todo UI-SOC-004).
     *  The host wires it to the shared-group `downloads` permission check so
     *  a peer without the grant cannot merge download records. Unset keeps
     *  the historical behavior (local toggle only); called on the frame
     *  path. */
    using MergeAuthorizer = std::function<bool(const QString& peer_device)>;
    void set_merge_authorizer(MergeAuthorizer authorizer);

public slots:
    /** 推送本机记录（host 在 DDC 链就位后事件/定时驱动；开关关 = 不发） */
    void push_records(const QString& device,
                      const QList<SyncedDownloadRecord>& records);

signals:
    /** 入向合并完成（applied = 传入条数，含更新）——UI 可刷新 */
    void merged(int applied);
    /** An inbound frame was refused by the group-permission authorizer. */
    void merge_rejected(const QString& device);

private:
    void on_frame(const QByteArray& frame);

    TransferTransport* transport_ = nullptr;
    MergeAuthorizer authorizer_;
};

} // namespace falcon::desktop
