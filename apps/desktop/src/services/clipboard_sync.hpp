/**
 * @file clipboard_sync.hpp
 * @brief 跨设备剪贴板同步（UI-SYNC-001）：开关 = LocalStore sync.clipboard
 *        单一事实源，通道 = TransferTransport 缝（真跨机走 DDC 链）。
 *
 * 剪贴板本身也是缝（ClipboardBridge）：生产接 QClipboard（QClipboardBridge
 * 适配），测试各自持独立内存剪贴板——同进程两「设备」互不串扰。
 *
 * 行为：本机复制纯文本 → kClipboard 帧发对端；收到 kClipboard 且开关开 →
 * 应用到本机剪贴板并发 text_received。回环抑制：远端来已应用的文本不再
 * 外发。开关关 = 双向不传播（发与收都停）；无 ACK，尽力而为。
 * 非文本 / 超过 512 KiB 的剪贴板内容不同步。
 *
 * @author Falcon Team
 * @date 2026-12-03
 */

#pragma once

#include <QObject>
#include <QString>

#include "services/file_transfer.hpp"

class QClipboard;

namespace falcon::desktop {

/** 同步文本上限（两侧同门）：超出整条跳过，不截断不报错 */
inline constexpr int kMaxClipboardBytes = 512 * 1024;

// ============================================================
// 剪贴板缝：生产 = QClipboard 适配；测试 = 独立内存剪贴板
// ============================================================

class ClipboardBridge : public QObject
{
    Q_OBJECT
public:
    explicit ClipboardBridge(QObject* parent = nullptr)
        : QObject(parent)
    {
    }
    virtual QString text() const = 0;
    virtual void set_text(const QString& text) = 0;

signals:
    void changed();
};

/** QClipboard 适配（dataChanged → changed） */
class QClipboardBridge : public ClipboardBridge
{
    Q_OBJECT
public:
    explicit QClipboardBridge(QClipboard* clipboard,
                              QObject* parent = nullptr);
    QString text() const override;
    void set_text(const QString& text) override;

private:
    QClipboard* clipboard_ = nullptr;
};

// ============================================================
// 同步服务
// ============================================================

class ClipboardSyncService : public QObject
{
    Q_OBJECT
public:
    explicit ClipboardSyncService(ClipboardBridge* clipboard,
                                  QObject* parent = nullptr);

    /** 绑定对端通道（生命周期归调用方）；重复 bind 换线 */
    void bind(TransferTransport* transport);
    void unbind();
    bool bound() const { return transport_ != nullptr; }

    /** 开关实时读 LocalStore sync.clipboard——页面开关一落盘即生效 */
    bool enabled() const;

signals:
    /** 远端剪贴板文本已应用到本机（UI 可做「已同步」提示） */
    void text_received(const QString& text);

private:
    void on_clipboard_changed();
    void on_frame(const QByteArray& frame);

    ClipboardBridge* clipboard_ = nullptr;
    TransferTransport* transport_ = nullptr;
    QString last_applied_; ///< 回环抑制：最近一次从远端应用的文本
};

} // namespace falcon::desktop
