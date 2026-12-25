#include "services/task_history_sync.hpp"

#include <utility>

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

#include "services/local_store.hpp"

namespace falcon::desktop {
namespace {

QJsonObject record_to_json(const SyncedDownloadRecord& record)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), record.task_id);
    obj.insert(QStringLiteral("name"), record.name);
    obj.insert(QStringLiteral("state"), record.state);
    obj.insert(QStringLiteral("t"), static_cast<double>(record.updated_at));
    return obj;
}

bool record_from_json(const QJsonObject& obj, SyncedDownloadRecord& record)
{
    record.task_id = obj.value(QStringLiteral("id")).toString();
    record.name = obj.value(QStringLiteral("name")).toString();
    record.state = obj.value(QStringLiteral("state")).toString();
    record.updated_at = static_cast<qint64>(
        obj.value(QStringLiteral("t")).toDouble());
    return !record.task_id.isEmpty();
}

} // namespace

QByteArray make_task_sync_frame(const QString& device,
                                const QList<SyncedDownloadRecord>& records)
{
    if (device.isEmpty() || records.isEmpty()) {
        return {};
    }
    QJsonArray array;
    int taken = 0;
    for (const SyncedDownloadRecord& record : records) {
        if (record.task_id.isEmpty()) {
            continue;  // 空 id 不上帧
        }
        if (++taken > kTaskSyncMaxRecords) {
            break;  // 超上限截断，先到先留
        }
        array.append(record_to_json(record));
    }
    if (array.isEmpty()) {
        return {};
    }
    QJsonObject body;
    body.insert(QStringLiteral("device"), device);
    body.insert(QStringLiteral("records"), array);
    return make_transfer_frame(TransferFrame::kTaskSync, body);
}

bool parse_task_sync_frame(const QByteArray& frame, QString& device,
                           QList<SyncedDownloadRecord>& records)
{
    TransferFrame type = TransferFrame::kOffer;
    QJsonObject body;
    QByteArray payload;
    if (!parse_transfer_frame(frame, type, body, payload)) {
        return false;
    }
    if (type != TransferFrame::kTaskSync || !payload.isEmpty()) {
        return false;
    }
    device = body.value(QStringLiteral("device")).toString();
    if (device.isEmpty()) {
        return false;
    }
    const QJsonArray array = body.value(QStringLiteral("records")).toArray();
    if (array.isEmpty()) {
        return false;
    }
    records.clear();
    for (const QJsonValue& value : array) {
        SyncedDownloadRecord record;
        if (record_from_json(value.toObject(), record)) {
            record.device = device;  // 来源设备 = 帧级标签（线上不带每条设备名）
            records.append(record);
        }
    }
    return !records.isEmpty();
}

void merge_synced_downloads(QList<SyncedDownloadRecord>& store,
                            const QList<SyncedDownloadRecord>& incoming)
{
    auto key_of = [](const SyncedDownloadRecord& record) {
        return qMakePair(record.task_id, record.device);
    };
    for (const SyncedDownloadRecord& record : incoming) {
        int existing = -1;
        for (int i = 0; i < store.size(); ++i) {
            if (key_of(store[i]) == key_of(record)) {
                existing = i;
                break;
            }
        }
        if (existing < 0) {
            store.append(record);  // 新键：追加
        } else if (record.updated_at > store[existing].updated_at) {
            store[existing] = record;  // 同键：新者胜（旧值永不回潮）
        }
    }
}

// ============================================================
// 服务
// ============================================================

DownloadHistorySyncService::DownloadHistorySyncService(QObject* parent)
    : QObject(parent)
{
}

void DownloadHistorySyncService::bind(TransferTransport* transport)
{
    if (transport_) {
        disconnect(transport_, &TransferTransport::frame_received, this,
                   &DownloadHistorySyncService::on_frame);
    }
    transport_ = transport;
    if (transport_) {
        connect(transport_, &TransferTransport::frame_received, this,
                &DownloadHistorySyncService::on_frame);
    }
}

void DownloadHistorySyncService::unbind()
{
    bind(nullptr);
}

bool DownloadHistorySyncService::enabled() const
{
    return LocalStore::instance().sync_settings().download_history;
}

void DownloadHistorySyncService::push_records(
    const QString& device, const QList<SyncedDownloadRecord>& records)
{
    if (!enabled() || !transport_) {
        return;  // 开关关 = 不外发
    }
    const QByteArray frame = make_task_sync_frame(device, records);
    if (!frame.isEmpty()) {
        transport_->send_frame(frame);
    }
}

void DownloadHistorySyncService::set_merge_authorizer(
    MergeAuthorizer authorizer)
{
    authorizer_ = std::move(authorizer);
}

void DownloadHistorySyncService::on_frame(const QByteArray& frame)
{
    QString device;
    QList<SyncedDownloadRecord> records;
    if (!enabled()) {
        return;  // 开关关 = 不收也不合并（停止传播）
    }
    if (!parse_task_sync_frame(frame, device, records)) {
        return;
    }
    // Group-permission gate (UI-SOC-004): a peer without the shared-group
    // `downloads` grant must not merge records, even with the local toggle on.
    if (authorizer_ && !authorizer_(device)) {
        emit merge_rejected(device);
        return;
    }
    LocalStore& store = LocalStore::instance();
    QList<SyncedDownloadRecord> combined = store.synced_downloads();
    merge_synced_downloads(combined, records);
    store.save_synced_downloads(combined);
    emit merged(records.size());
}

} // namespace falcon::desktop
