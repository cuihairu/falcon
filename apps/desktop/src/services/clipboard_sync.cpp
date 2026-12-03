#include "services/clipboard_sync.hpp"

#include <QClipboard>

#include "services/local_store.hpp"

namespace falcon::desktop {

// ============================================================
// QClipboard 适配
// ============================================================

QClipboardBridge::QClipboardBridge(QClipboard* clipboard, QObject* parent)
    : ClipboardBridge(parent)
    , clipboard_(clipboard)
{
    if (clipboard_) {
        connect(clipboard_, &QClipboard::dataChanged, this,
                [this] { emit changed(); });
    }
}

QString QClipboardBridge::text() const
{
    return clipboard_ ? clipboard_->text() : QString();
}

void QClipboardBridge::set_text(const QString& text)
{
    if (clipboard_) {
        clipboard_->setText(text);
    }
}

// ============================================================
// 同步服务
// ============================================================

ClipboardSyncService::ClipboardSyncService(ClipboardBridge* clipboard,
                                           QObject* parent)
    : QObject(parent)
    , clipboard_(clipboard)
{
    if (clipboard_) {
        connect(clipboard_, &ClipboardBridge::changed, this,
                &ClipboardSyncService::on_clipboard_changed);
    }
}

void ClipboardSyncService::bind(TransferTransport* transport)
{
    if (transport_) {
        disconnect(transport_, &TransferTransport::frame_received, this,
                   &ClipboardSyncService::on_frame);
    }
    transport_ = transport;
    if (transport_) {
        connect(transport_, &TransferTransport::frame_received, this,
                &ClipboardSyncService::on_frame);
    }
}

void ClipboardSyncService::unbind()
{
    bind(nullptr);
}

bool ClipboardSyncService::enabled() const
{
    return LocalStore::instance().sync_settings().clipboard;
}

void ClipboardSyncService::on_clipboard_changed()
{
    if (!enabled() || !transport_) {
        return;  // 开关关 = 不外发
    }
    const QString text = clipboard_->text();
    if (text.isEmpty() || text == last_applied_) {
        return;  // 非文本落点 text() 为空；回环抑制
    }
    const QByteArray payload = text.toUtf8();
    if (payload.size() > kMaxClipboardBytes) {
        return;  // 超限整条跳过
    }
    transport_->send_frame(make_transfer_frame(
        TransferFrame::kClipboard, QJsonObject{}, payload));
}

void ClipboardSyncService::on_frame(const QByteArray& frame)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return;
    }
    if (type != TransferFrame::kClipboard || !enabled() || !clipboard_) {
        return;  // 开关关 = 不收也不应用（停止传播）
    }
    if (payload.isEmpty() || payload.size() > kMaxClipboardBytes) {
        return;
    }
    const QString text = QString::fromUtf8(payload);
    if (text.isEmpty() || text == last_applied_) {
        return;
    }
    last_applied_ = text;
    clipboard_->set_text(text);
    emit text_received(text);
}

} // namespace falcon::desktop

#include "clipboard_sync.moc"
