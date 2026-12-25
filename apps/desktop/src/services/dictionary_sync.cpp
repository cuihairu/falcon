#include "services/dictionary_sync.hpp"

#include <utility>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace falcon::desktop {
namespace {

constexpr int kDictWordMaxChars = 64;

} // namespace

QByteArray make_dict_sync_frame(const QString& device,
                                const QVector<DictionaryEntry>& entries)
{
    if (device.isEmpty() || entries.isEmpty()) {
        return {};
    }
    QJsonArray array;
    int taken = 0;
    for (const DictionaryEntry& entry : entries) {
        if (entry.word.trimmed().isEmpty()) {
            continue;  // 空词不上帧
        }
        if (++taken > kDictSyncMaxEntries) {
            break;  // 超上限截断，先到先留
        }
        QJsonObject obj;
        obj.insert(QStringLiteral("w"), entry.word);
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
    return make_transfer_frame(TransferFrame::kDictSync, body);
}

bool parse_dict_sync_frame(const QByteArray& frame, QString& device,
                           QVector<DictionaryEntry>& entries)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return false;
    }
    if (type != TransferFrame::kDictSync || !payload.isEmpty()) {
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
        DictionaryEntry entry;
        entry.word = obj.value(QStringLiteral("w")).toString();
        entry.present = obj.value(QStringLiteral("on")).toBool(true);
        entry.updated_at =
            static_cast<qint64>(obj.value(QStringLiteral("t")).toDouble());
        if (!entry.word.trimmed().isEmpty()
            && entry.word.size() <= kDictWordMaxChars) {
            entries.append(entry);
        }
    }
    return !entries.isEmpty();
}

void merge_dictionary_entries(QVector<DictionaryEntry>& store,
                              const QVector<DictionaryEntry>& incoming)
{
    for (const DictionaryEntry& entry : incoming) {
        int existing = -1;
        for (int i = 0; i < store.size(); ++i) {
            if (store[i].word == entry.word) {
                existing = i;
                break;
            }
        }
        if (existing < 0) {
            store.append(entry);  // 新词：追加
        } else if (entry.updated_at > store[existing].updated_at) {
            store[existing] = entry;  // 条目级时钟严格新者胜（并列不动）
        }
    }
}

// ============================================================
// 服务
// ============================================================

DictionarySyncService::DictionarySyncService(QObject* parent)
    : QObject(parent)
{
}

void DictionarySyncService::bind(TransferTransport* transport)
{
    if (transport_) {
        disconnect(transport_, &TransferTransport::frame_received, this,
                   &DictionarySyncService::on_frame);
    }
    transport_ = transport;
    if (transport_) {
        connect(transport_, &TransferTransport::frame_received, this,
                &DictionarySyncService::on_frame);
    }
}

void DictionarySyncService::unbind()
{
    bind(nullptr);
}

bool DictionarySyncService::enabled() const
{
    return LocalStore::instance().sync_settings().dictionary;
}

void DictionarySyncService::push_snapshot(const QString& device)
{
    if (!enabled() || !transport_) {
        return;  // 开关关 = 不外发
    }
    const QByteArray frame =
        make_dict_sync_frame(device, LocalStore::instance().dictionary_entries());
    if (!frame.isEmpty()) {
        transport_->send_frame(frame);
    }
}

void DictionarySyncService::set_merge_authorizer(MergeAuthorizer authorizer)
{
    authorizer_ = std::move(authorizer);
}

void DictionarySyncService::on_frame(const QByteArray& frame)
{
    if (!enabled()) {
        return;  // 开关关 = 不收也不合并（停止传播）
    }
    QString device;
    QVector<DictionaryEntry> entries;
    if (!parse_dict_sync_frame(frame, device, entries)) {
        return;
    }
    // Group-permission gate (UI-SOC-004): a peer without the shared-group
    // `dictionary` grant must not merge entries, even with the local toggle on.
    if (authorizer_ && !authorizer_(device)) {
        emit merge_rejected(device);
        return;
    }
    LocalStore& store = LocalStore::instance();
    QVector<DictionaryEntry> combined = store.dictionary_entries();
    merge_dictionary_entries(combined, entries);
    store.save_dictionary_entries(combined);
    emit merged(entries.size());
}

} // namespace falcon::desktop
