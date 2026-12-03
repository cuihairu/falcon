#include "services/phrase_sync.hpp"

#include <QJsonArray>
#include <QJsonObject>

namespace falcon::desktop {

QByteArray make_phrase_sync_frame(const QString& device,
                                  const QVector<PhraseEntry>& entries)
{
    if (device.isEmpty() || entries.isEmpty()) {
        return {};
    }
    QJsonArray array;
    int taken = 0;
    for (const PhraseEntry& entry : entries) {
        if (entry.id.isEmpty() || entry.text.trimmed().isEmpty()) {
            continue;  // 无主/空文本不上帧
        }
        if (++taken > kPhraseSyncMaxEntries) {
            break;  // 超上限截断，先到先留
        }
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), entry.id);
        obj.insert(QStringLiteral("text"), entry.text);
        obj.insert(QStringLiteral("on"), entry.present);
        obj.insert(QStringLiteral("t"), static_cast<double>(entry.updated_at));
        array.append(obj);
    }
    if (array.isEmpty()) {
        return {};
    }
    QJsonObject body;
    body.insert(QStringLiteral("device"), device);
    body.insert(QStringLiteral("entries"), array);
    return make_transfer_frame(TransferFrame::kPhraseSync, body);
}

bool parse_phrase_sync_frame(const QByteArray& frame, QString& device,
                             QVector<PhraseEntry>& entries)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return false;
    }
    if (type != TransferFrame::kPhraseSync || !payload.isEmpty()) {
        return false;
    }
    device = body.value(QStringLiteral("device")).toString();
    if (device.isEmpty()) {
        return false;
    }
    const QJsonArray array = body.value(QStringLiteral("entries")).toArray();
    if (array.isEmpty()) {
        return false;
    }
    entries.clear();
    for (const QJsonValue& value : array) {
        const QJsonObject obj = value.toObject();
        PhraseEntry entry;
        entry.id = obj.value(QStringLiteral("id")).toString();
        entry.text = obj.value(QStringLiteral("text")).toString();
        entry.present = obj.value(QStringLiteral("on")).toBool(true);
        entry.updated_at =
            static_cast<qint64>(obj.value(QStringLiteral("t")).toDouble());
        if (!entry.id.isEmpty() && !entry.text.trimmed().isEmpty()) {
            entries.append(entry);
        }
    }
    return !entries.isEmpty();
}

void merge_phrase_entries(QVector<PhraseEntry>& store,
                          const QVector<PhraseEntry>& incoming)
{
    for (const PhraseEntry& entry : incoming) {
        int existing = -1;
        for (int i = 0; i < store.size(); ++i) {
            if (store[i].id == entry.id) {
                existing = i;
                break;
            }
        }
        if (existing < 0) {
            store.append(entry);  // 新 id：追加
        } else if (entry.updated_at > store[existing].updated_at) {
            store[existing] = entry;  // 条目级时钟严格新者胜（并列不动）
        }
    }
}

// ============================================================
// 服务
// ============================================================

PhraseSyncService::PhraseSyncService(QObject* parent)
    : QObject(parent)
{
}

void PhraseSyncService::bind(TransferTransport* transport)
{
    if (transport_) {
        disconnect(transport_, &TransferTransport::frame_received, this,
                   &PhraseSyncService::on_frame);
    }
    transport_ = transport;
    if (transport_) {
        connect(transport_, &TransferTransport::frame_received, this,
                &PhraseSyncService::on_frame);
    }
}

void PhraseSyncService::unbind()
{
    bind(nullptr);
}

bool PhraseSyncService::enabled() const
{
    return LocalStore::instance().sync_settings().phrases;
}

void PhraseSyncService::push_snapshot(const QString& device)
{
    if (!enabled() || !transport_) {
        return;  // 开关关 = 不外发
    }
    const QByteArray frame =
        make_phrase_sync_frame(device, LocalStore::instance().phrase_entries());
    if (!frame.isEmpty()) {
        transport_->send_frame(frame);
    }
}

void PhraseSyncService::on_frame(const QByteArray& frame)
{
    if (!enabled()) {
        return;  // 开关关 = 不收也不合并（停止传播，本机数据原样保留）
    }
    QString device;
    QVector<PhraseEntry> entries;
    if (!parse_phrase_sync_frame(frame, device, entries)) {
        return;
    }
    LocalStore& store = LocalStore::instance();
    QVector<PhraseEntry> combined = store.phrase_entries();
    merge_phrase_entries(combined, entries);
    store.save_phrase_entries(combined);
    emit merged(entries.size());
}

} // namespace falcon::desktop
