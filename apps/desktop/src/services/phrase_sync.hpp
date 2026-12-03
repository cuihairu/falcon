/**
 * @file phrase_sync.hpp
 * @brief 常用语同步（UI-SYNC-004）：PHRASESYNC(0x0C) 快照（含墓碑）+
 *        条目级 t 胜合并——增/改/删三类操作经时钟收敛，两端一致。
 *
 * 真值在 LocalStore（phrase_entries，id 跨修改稳定）；开关 = LocalStore
 * sync.phrases 实时读，且只是**传播门**——关闭不改本机数据。通道 =
 * TransferTransport 缝（真跨机走 DDC 链）。设计文档：device-transfer.md 4h。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

#include "services/file_transfer.hpp"
#include "services/local_store.hpp"

namespace falcon::desktop {

/** 单帧短语数上限 */
inline constexpr int kPhraseSyncMaxEntries = 500;

/** 组 PHRASESYNC 帧：空文本/空 id 剔除、超上限截断（先到先留）、无条目空 */
QByteArray make_phrase_sync_frame(const QString& device,
                                  const QVector<PhraseEntry>& entries);

/** 拆 PHRASESYNC 帧；形状非法（无 device / 空条目 / 裸载荷）返回 false */
bool parse_phrase_sync_frame(const QByteArray& frame, QString& device,
                             QVector<PhraseEntry>& entries);

/** 纯合并：键 = id；条目级 updated_at 严格新者胜（增/改/删同规则），
 *  并列保留本地行不振荡；幂等无重复。store 原位更新（保持既有顺序）。 */
void merge_phrase_entries(QVector<PhraseEntry>& store,
                          const QVector<PhraseEntry>& incoming);

// ============================================================
// 服务：出向快照 push + 入向 merge（开关=传播门，不碰本机数据）
// ============================================================

class PhraseSyncService : public QObject
{
    Q_OBJECT
public:
    explicit PhraseSyncService(QObject* parent = nullptr);

    /** 绑定对端通道（生命周期归调用方）；重复 bind 换线 */
    void bind(TransferTransport* transport);
    void unbind();
    bool bound() const { return transport_ != nullptr; }

    /** 开关实时读 LocalStore sync.phrases——页面开关一落盘即生效 */
    bool enabled() const;

public slots:
    /** 推送本机常用语快照（真值读 LocalStore；开关关 = 不发） */
    void push_snapshot(const QString& device);

signals:
    /** 入向合并完成（applied = 传入条数）——UI 可刷新 */
    void merged(int applied);

private:
    void on_frame(const QByteArray& frame);

    TransferTransport* transport_ = nullptr;
};

} // namespace falcon::desktop
