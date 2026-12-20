/**
 * @file local_store_social.cpp
 * @brief LocalStore 域数据：配对设备 / NAS 节点 / 好友 / 请求 / 分享组 / 记录
 * @author Falcon Team
 * @date 2026-11-27
 */

#include "local_store.hpp"

#include <QDateTime>
#include <QJsonValue>

namespace falcon::desktop {

namespace {

/** 一次性码规范形（取数字串）；与 local_store.cpp 的 normalized_code 同语义，
 *  TU 本地各留一份（匿名空间互不可见） */
QString normalized_code(const QString& code)
{
    QString out;
    for (const QChar& ch : code) {
        if (ch.isDigit()) {
            out += ch;
        }
    }
    return out;
}

QStringList json_to_string_list(const QJsonValue& value)
{
    QStringList out;
    if (!value.isArray()) {
        return out;
    }
    for (const QJsonValue& item : value.toArray()) {
        out.append(item.toString());
    }
    return out;
}

QJsonArray string_list_to_json(const QStringList& list)
{
    QJsonArray array;
    for (const QString& item : list) {
        array.append(item);
    }
    return array;
}

QString json_string(const QJsonObject& obj, const char* key)
{
    return obj.value(QString::fromUtf8(key)).toString();
}

qint64 json_epoch(const QJsonObject& obj, const char* key)
{
    return static_cast<qint64>(obj.value(QString::fromUtf8(key)).toDouble());
}

} // namespace

// ============================================================
// 配对设备
// ============================================================
QVector<PairedDevice> LocalStore::paired_devices() const
{
    QMutexLocker locker(&mutex_);
    QVector<PairedDevice> out;
    for (const QJsonValue& value : read_array(QStringLiteral("devices"))) {
        const QJsonObject obj = value.toObject();
        PairedDevice d;
        d.id = json_string(obj, "id");
        d.name = json_string(obj, "name");
        d.platform = json_string(obj, "platform");
        d.code = json_string(obj, "code");
        d.paired_at = json_epoch(obj, "paired_at");
        d.online = obj.value(QStringLiteral("online")).toBool(true);
        out.append(d);
    }
    return out;
}

bool LocalStore::add_paired_device(const PairedDevice& device)
{
    QMutexLocker locker(&mutex_);
    QJsonArray devices = read_array(QStringLiteral("devices"));
    for (const QJsonValue& value : devices) {
        if (value.toObject().value(QStringLiteral("id")).toString() == device.id) {
            return false;
        }
    }
    QJsonObject obj;
    obj[QStringLiteral("id")] = device.id.isEmpty() ? make_id(QStringLiteral("dev_")) : device.id;
    obj[QStringLiteral("name")] = device.name;
    obj[QStringLiteral("platform")] = device.platform;
    obj[QStringLiteral("code")] = device.code;
    obj[QStringLiteral("paired_at")] = static_cast<double>(
        device.paired_at > 0 ? device.paired_at : QDateTime::currentSecsSinceEpoch());
    obj[QStringLiteral("online")] = device.online;
    devices.append(obj);
    write_array(QStringLiteral("devices"), devices);
    return true;
}

bool LocalStore::remove_paired_device(const QString& id)
{
    QMutexLocker locker(&mutex_);
    QJsonArray devices = read_array(QStringLiteral("devices"));
    QJsonArray fresh;
    bool removed = false;
    for (const QJsonValue& value : devices) {
        if (value.toObject().value(QStringLiteral("id")).toString() == id) {
            removed = true;
        } else {
            fresh.append(value);
        }
    }
    if (removed) {
        write_array(QStringLiteral("devices"), fresh);
    }
    return removed;
}

// ============================================================
// NAS 节点
// ============================================================
QVector<NasNode> LocalStore::nas_nodes() const
{
    QMutexLocker locker(&mutex_);
    QVector<NasNode> out;
    for (const QJsonValue& value : read_array(QStringLiteral("nodes"))) {
        const QJsonObject obj = value.toObject();
        NasNode n;
        n.id = json_string(obj, "id");
        n.name = json_string(obj, "name");
        n.protocol = json_string(obj, "protocol");
        n.endpoint = json_string(obj, "endpoint");
        n.access_key = json_string(obj, "access_key");
        n.secret_key = json_string(obj, "secret_key");
        n.region = json_string(obj, "region");
        n.bucket = json_string(obj, "bucket");
        n.capabilities = json_to_string_list(obj.value(QStringLiteral("capabilities")));
        n.online = obj.value(QStringLiteral("online")).toBool(false);
        n.added_at = json_epoch(obj, "added_at");
        out.append(n);
    }
    return out;
}

bool LocalStore::add_nas_node(const NasNode& node)
{
    QMutexLocker locker(&mutex_);
    QJsonArray nodes = read_array(QStringLiteral("nodes"));
    for (const QJsonValue& value : nodes) {
        if (value.toObject().value(QStringLiteral("id")).toString() == node.id) {
            return false;
        }
    }
    QJsonObject obj;
    obj[QStringLiteral("id")] = node.id.isEmpty() ? make_id(QStringLiteral("node_")) : node.id;
    obj[QStringLiteral("name")] = node.name;
    obj[QStringLiteral("protocol")] = node.protocol;
    obj[QStringLiteral("endpoint")] = node.endpoint;
    obj[QStringLiteral("access_key")] = node.access_key;
    obj[QStringLiteral("secret_key")] = node.secret_key;
    obj[QStringLiteral("region")] = node.region;
    if (!node.bucket.isEmpty()) {
        obj[QStringLiteral("bucket")] = node.bucket;
    }
    obj[QStringLiteral("capabilities")] = string_list_to_json(node.capabilities);
    obj[QStringLiteral("online")] = node.online;
    obj[QStringLiteral("added_at")] = static_cast<double>(
        node.added_at > 0 ? node.added_at : QDateTime::currentSecsSinceEpoch());
    nodes.append(obj);
    write_array(QStringLiteral("nodes"), nodes);
    return true;
}

bool LocalStore::remove_nas_node(const QString& id)
{
    QMutexLocker locker(&mutex_);
    QJsonArray nodes = read_array(QStringLiteral("nodes"));
    QJsonArray fresh;
    bool removed = false;
    for (const QJsonValue& value : nodes) {
        if (value.toObject().value(QStringLiteral("id")).toString() == id) {
            removed = true;
        } else {
            fresh.append(value);
        }
    }
    if (removed) {
        write_array(QStringLiteral("nodes"), fresh);
    }
    return removed;
}

// ============================================================
// 好友
// ============================================================
QVector<Friend> LocalStore::friends() const
{
    QMutexLocker locker(&mutex_);
    QVector<Friend> out;
    for (const QJsonValue& value : read_array(QStringLiteral("friends"))) {
        const QJsonObject obj = value.toObject();
        Friend f;
        f.id = json_string(obj, "id");
        f.name = json_string(obj, "name");
        f.device_count = static_cast<int>(obj.value(QStringLiteral("device_count")).toInt());
        f.note = json_string(obj, "note");
        f.added_at = json_epoch(obj, "added_at");
        out.append(f);
    }
    return out;
}

bool LocalStore::add_friend(const Friend& friend_item)
{
    QMutexLocker locker(&mutex_);
    QJsonArray friends = read_array(QStringLiteral("friends"));
    for (const QJsonValue& value : friends) {
        if (value.toObject().value(QStringLiteral("name")).toString() == friend_item.name) {
            return false;
        }
    }
    QJsonObject obj;
    obj[QStringLiteral("id")] = friend_item.id.isEmpty() ? make_id(QStringLiteral("fr_")) : friend_item.id;
    obj[QStringLiteral("name")] = friend_item.name;
    obj[QStringLiteral("device_count")] = friend_item.device_count;
    obj[QStringLiteral("note")] = friend_item.note;
    obj[QStringLiteral("added_at")] = static_cast<double>(
        friend_item.added_at > 0 ? friend_item.added_at : QDateTime::currentSecsSinceEpoch());
    friends.append(obj);
    write_array(QStringLiteral("friends"), friends);
    return true;
}

bool LocalStore::remove_friend(const QString& id)
{
    QMutexLocker locker(&mutex_);
    QJsonArray friends = read_array(QStringLiteral("friends"));
    QJsonArray fresh;
    bool removed = false;
    for (const QJsonValue& value : friends) {
        if (value.toObject().value(QStringLiteral("id")).toString() == id) {
            removed = true;
        } else {
            fresh.append(value);
        }
    }
    if (removed) {
        write_array(QStringLiteral("friends"), fresh);
    }
    return removed;
}

// ============================================================
// 好友请求
// ============================================================
QVector<FriendRequest> LocalStore::friend_requests() const
{
    QMutexLocker locker(&mutex_);
    QVector<FriendRequest> out;
    for (const QJsonValue& value : read_array(QStringLiteral("requests"))) {
        const QJsonObject obj = value.toObject();
        FriendRequest r;
        r.id = json_string(obj, "id");
        r.name = json_string(obj, "name");
        r.message = json_string(obj, "message");
        r.created_at = json_epoch(obj, "created_at");
        out.append(r);
    }
    return out;
}

bool LocalStore::add_friend_request(const FriendRequest& request)
{
    QMutexLocker locker(&mutex_);
    QJsonArray requests = read_array(QStringLiteral("requests"));
    QJsonObject obj;
    obj[QStringLiteral("id")] = request.id.isEmpty() ? make_id(QStringLiteral("req_")) : request.id;
    obj[QStringLiteral("name")] = request.name;
    obj[QStringLiteral("message")] = request.message;
    obj[QStringLiteral("created_at")] = static_cast<double>(
        request.created_at > 0 ? request.created_at : QDateTime::currentSecsSinceEpoch());
    requests.append(obj);
    write_array(QStringLiteral("requests"), requests);
    return true;
}

bool LocalStore::resolve_friend_request(const QString& id, bool accept)
{
    QMutexLocker locker(&mutex_);
    QJsonArray requests = read_array(QStringLiteral("requests"));
    QString name;
    QJsonArray fresh;
    for (const QJsonValue& value : requests) {
        const QJsonObject obj = value.toObject();
        if (obj.value(QStringLiteral("id")).toString() == id) {
            name = obj.value(QStringLiteral("name")).toString();
        } else {
            fresh.append(value);
        }
    }
    if (name.isEmpty()) {
        return false;
    }
    write_array(QStringLiteral("requests"), fresh);
    if (accept) {
        // 注意：此处已持锁，不能调用同样加锁的 add_friend（QMutex 非递归）
        QJsonArray friends = read_array(QStringLiteral("friends"));
        QJsonObject f;
        f[QStringLiteral("id")] = make_id(QStringLiteral("fr_"));
        f[QStringLiteral("name")] = name;
        f[QStringLiteral("device_count")] = 0;
        f[QStringLiteral("note")] = QStringLiteral("通过匹配码添加");
        f[QStringLiteral("added_at")] = static_cast<double>(QDateTime::currentSecsSinceEpoch());
        friends.append(f);
        write_array(QStringLiteral("friends"), friends);
    }
    return true;
}

// ============================================================
// 分享组
// ============================================================
QVector<ShareGroup> LocalStore::share_groups() const
{
    QMutexLocker locker(&mutex_);
    QVector<ShareGroup> out;
    for (const QJsonValue& value : read_array(QStringLiteral("groups"))) {
        const QJsonObject obj = value.toObject();
        ShareGroup g;
        g.id = json_string(obj, "id");
        g.name = json_string(obj, "name");
        g.members = json_to_string_list(obj.value(QStringLiteral("members")));
        g.device_count = static_cast<int>(obj.value(QStringLiteral("device_count")).toInt());
        g.active = obj.value(QStringLiteral("active")).toBool(true);
        g.created_at = json_epoch(obj, "created_at");
        out.append(g);
    }
    return out;
}

bool LocalStore::add_share_group(const ShareGroup& group)
{
    QMutexLocker locker(&mutex_);
    QJsonArray groups = read_array(QStringLiteral("groups"));
    QJsonObject obj;
    obj[QStringLiteral("id")] = group.id.isEmpty() ? make_id(QStringLiteral("grp_")) : group.id;
    obj[QStringLiteral("name")] = group.name;
    obj[QStringLiteral("members")] = string_list_to_json(group.members);
    obj[QStringLiteral("device_count")] = group.device_count;
    obj[QStringLiteral("active")] = group.active;
    obj[QStringLiteral("created_at")] = static_cast<double>(
        group.created_at > 0 ? group.created_at : QDateTime::currentSecsSinceEpoch());
    groups.append(obj);
    write_array(QStringLiteral("groups"), groups);
    return true;
}

bool LocalStore::remove_share_group(const QString& id)
{
    QMutexLocker locker(&mutex_);
    QJsonArray groups = read_array(QStringLiteral("groups"));
    QJsonArray fresh;
    bool removed = false;
    for (const QJsonValue& value : groups) {
        if (value.toObject().value(QStringLiteral("id")).toString() == id) {
            removed = true;
        } else {
            fresh.append(value);
        }
    }
    if (removed) {
        write_array(QStringLiteral("groups"), fresh);
    }
    return removed;
}

// ============================================================
// 分享记录
// ============================================================
QVector<ShareRecord> LocalStore::share_records() const
{
    QMutexLocker locker(&mutex_);
    QVector<ShareRecord> out;
    for (const QJsonValue& value : read_array(QStringLiteral("records"))) {
        const QJsonObject obj = value.toObject();
        ShareRecord r;
        r.id = json_string(obj, "id");
        r.content = json_string(obj, "content");
        r.target = json_string(obj, "target");
        r.method = json_string(obj, "method");
        r.status = json_string(obj, "status");
        r.size = json_string(obj, "size");
        r.created_at = json_epoch(obj, "created_at");
        out.append(r);
    }
    return out;
}

bool LocalStore::add_share_record(const ShareRecord& record)
{
    QMutexLocker locker(&mutex_);
    // 分享记录绝不存一次性码（UI-SEND-006）：content/target/method 任一
    // 字段规范形等于在效码即拒存，不落盘
    const qint64 now = QDateTime::currentSecsSinceEpoch();
    const QString content_n = normalized_code(record.content);
    const QString target_n = normalized_code(record.target);
    const QString method_n = normalized_code(record.method);
    for (const QJsonValue& value : read_array(QStringLiteral("codes"))) {
        const QJsonObject item = value.toObject();
        if (item.value(QStringLiteral("expires_at")).toDouble() <= now) {
            continue;
        }
        const QString code_n = normalized_code(
            item.value(QStringLiteral("code")).toString());
        if ((!content_n.isEmpty() && content_n == code_n) ||
            (!target_n.isEmpty() && target_n == code_n) ||
            (!method_n.isEmpty() && method_n == code_n)) {
            return false;
        }
    }
    QJsonArray records = read_array(QStringLiteral("records"));
    QJsonObject obj;
    obj[QStringLiteral("id")] = record.id.isEmpty() ? make_id(QStringLiteral("rec_")) : record.id;
    obj[QStringLiteral("content")] = record.content;
    obj[QStringLiteral("target")] = record.target;
    obj[QStringLiteral("method")] = record.method;
    obj[QStringLiteral("status")] = record.status;
    obj[QStringLiteral("size")] = record.size;
    obj[QStringLiteral("created_at")] = static_cast<double>(
        record.created_at > 0 ? record.created_at : QDateTime::currentSecsSinceEpoch());
    records.append(obj);
    write_array(QStringLiteral("records"), records);
    return true;
}

bool LocalStore::update_share_record_status(const QString& record_id,
                                            const QString& status)
{
    QMutexLocker locker(&mutex_);
    QJsonArray records = read_array(QStringLiteral("records"));
    bool hit = false;
    for (QJsonValueRef value : records) {
        QJsonObject obj = value.toObject();
        if (obj.value(QStringLiteral("id")).toString() == record_id) {
            obj[QStringLiteral("status")] = status;
            value = obj;
            hit = true;
            break;
        }
    }
    if (hit) {
        write_array(QStringLiteral("records"), records);
    }
    return hit;
}

bool LocalStore::clear_share_records()
{
    QMutexLocker locker(&mutex_);
    write_array(QStringLiteral("records"), QJsonArray());
    return true;
}

// ============================================================
// 局域网资源公告（LAN-005）
// ============================================================
QVector<LanResource> LocalStore::lan_resources() const
{
    QMutexLocker locker(&mutex_);
    QVector<LanResource> out;
    for (const QJsonValue& value : read_array(QStringLiteral("lan_resources"))) {
        const QJsonObject obj = value.toObject();
        LanResource resource;
        resource.id = json_string(obj, "id");
        resource.title = json_string(obj, "title");
        resource.path = json_string(obj, "path");
        resource.url = json_string(obj, "url");
        resource.owner = json_string(obj, "owner");
        resource.network_id = json_string(obj, "network_id");
        resource.allowed_groups = json_to_string_list(obj.value(QStringLiteral("allowed_groups")));
        resource.allowed_devices = json_to_string_list(obj.value(QStringLiteral("allowed_devices")));
        resource.explicitly_published = obj.value(QStringLiteral("explicitly_published")).toBool(false);
        resource.revoked = obj.value(QStringLiteral("revoked")).toBool(false);
        resource.expires_at = json_epoch(obj, "expires_at");
        resource.created_at = json_epoch(obj, "created_at");
        out.append(resource);
    }
    return out;
}

bool LocalStore::upsert_lan_resource(const LanResource& resource)
{
    QMutexLocker locker(&mutex_);
    QJsonArray resources = read_array(QStringLiteral("lan_resources"));
    const QString id = resource.id.isEmpty() ? make_id(QStringLiteral("lan_")) : resource.id;
    int target_index = -1;
    for (int i = 0; i < resources.size(); ++i) {
        if (resources.at(i).toObject().value(QStringLiteral("id")).toString() == id) {
            target_index = i;
            break;
        }
    }
    if (target_index < 0) {
        QJsonObject obj;
        obj[QStringLiteral("id")] = id;
        resources.append(obj);
        target_index = resources.size() - 1;
    }

    // QJsonArray::operator[] 返回 QJsonValueRef，先拷贝再整体写回。
    QJsonObject saved = resources.at(target_index).toObject();
    saved[QStringLiteral("id")] = id;
    saved[QStringLiteral("title")] = resource.title;
    saved[QStringLiteral("path")] = resource.path;
    saved[QStringLiteral("url")] = resource.url;
    saved[QStringLiteral("owner")] = resource.owner;
    saved[QStringLiteral("network_id")] = resource.network_id;
    saved[QStringLiteral("allowed_groups")] = string_list_to_json(resource.allowed_groups);
    saved[QStringLiteral("allowed_devices")] = string_list_to_json(resource.allowed_devices);
    saved[QStringLiteral("explicitly_published")] = resource.explicitly_published;
    saved[QStringLiteral("revoked")] = resource.revoked;
    saved[QStringLiteral("expires_at")] = static_cast<double>(resource.expires_at);
    saved[QStringLiteral("created_at")] = static_cast<double>(
        resource.created_at > 0 ? resource.created_at : QDateTime::currentSecsSinceEpoch());
    resources[target_index] = saved;
    write_array(QStringLiteral("lan_resources"), resources);
    return true;
}

bool LocalStore::revoke_lan_resource(const QString& id)
{
    QMutexLocker locker(&mutex_);
    QJsonArray resources = read_array(QStringLiteral("lan_resources"));
    bool hit = false;
    for (QJsonValueRef value : resources) {
        QJsonObject obj = value.toObject();
        if (obj.value(QStringLiteral("id")).toString() != id) continue;
        // 保留 explicit_published 原值，策略以 revoked 优先给出明确拒绝原因。
        obj[QStringLiteral("revoked")] = true;
        value = obj;
        hit = true;
        break;
    }
    if (hit) write_array(QStringLiteral("lan_resources"), resources);
    return hit;
}

QString share_status_label(const QString& status)
{
    if (status == QLatin1String(share_status::kSending)) {
        return QObject::tr("发送中");
    }
    if (status == QLatin1String(share_status::kCompleted)) {
        return QObject::tr("已完成");
    }
    if (status == QLatin1String(share_status::kCanceled)) {
        return QObject::tr("已取消");
    }
    if (status == QLatin1String(share_status::kFailed)) {
        return QObject::tr("失败");
    }
    return status;  // 旧记录自由文本（如「本机演示」）原样透传
}

// ---- 跨设备下载记录（UI-SYNC-002）：原样存取，合并不变式在引擎层 ----

QVector<SyncedDownloadRecord> LocalStore::synced_downloads() const
{
    QMutexLocker locker(&mutex_);
    QVector<SyncedDownloadRecord> out;
    for (const QJsonValue& value :
         read_array(QStringLiteral("synced_downloads"))) {
        const QJsonObject obj = value.toObject();
        SyncedDownloadRecord r;
        r.task_id = json_string(obj, "id");
        r.device = json_string(obj, "device");
        r.name = json_string(obj, "name");
        r.state = json_string(obj, "state");
        r.updated_at = json_epoch(obj, "t");
        out.append(r);
    }
    return out;
}

void LocalStore::save_synced_downloads(
    const QVector<SyncedDownloadRecord>& records)
{
    QMutexLocker locker(&mutex_);
    QJsonArray array;
    for (const SyncedDownloadRecord& r : records) {
        QJsonObject obj;
        obj.insert(QStringLiteral("id"), r.task_id);
        obj.insert(QStringLiteral("device"), r.device);
        obj.insert(QStringLiteral("name"), r.name);
        obj.insert(QStringLiteral("state"), r.state);
        obj.insert(QStringLiteral("t"), static_cast<double>(r.updated_at));
        array.append(obj);
    }
    root_[QStringLiteral("synced_downloads")] = array;
    save();
}

// ---- 个人词库（UI-SYNC-003）：墓碑保留行，条目级时钟 ----

namespace {

bool dictionary_word_valid(const QString& raw, QString& trimmed)
{
    trimmed = raw.trimmed();
    return !trimmed.isEmpty() && trimmed.size() <= 64;
}

} // namespace

QVector<DictionaryEntry> LocalStore::dictionary_entries() const
{
    QMutexLocker locker(&mutex_);
    QVector<DictionaryEntry> out;
    for (const QJsonValue& value :
         read_array(QStringLiteral("dictionary_entries"))) {
        const QJsonObject obj = value.toObject();
        DictionaryEntry e;
        e.word = json_string(obj, "w");
        e.present = obj.value(QStringLiteral("on")).toBool(true);
        e.updated_at = json_epoch(obj, "t");
        out.append(e);
    }
    return out;
}

QStringList LocalStore::dictionary_words() const
{
    QMutexLocker locker(&mutex_);
    QStringList words;
    for (const QJsonValue& value :
         read_array(QStringLiteral("dictionary_entries"))) {
        const QJsonObject obj = value.toObject();
        if (obj.value(QStringLiteral("on")).toBool(true)) {
            words << json_string(obj, "w");
        }
    }
    return words;
}

bool LocalStore::add_dictionary_word(const QString& word)
{
    QString trimmed;
    if (!dictionary_word_valid(word, trimmed)) {
        return false;
    }
    QMutexLocker locker(&mutex_);
    QJsonArray array = read_array(QStringLiteral("dictionary_entries"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (QJsonValueRef value : array) {
        QJsonObject obj = value.toObject();
        if (json_string(obj, "w") == trimmed) {
            if (obj.value(QStringLiteral("on")).toBool(true)) {
                return false;  // 已在册
            }
            obj.insert(QStringLiteral("on"), true);  // 复活墓碑
            obj.insert(QStringLiteral("t"), static_cast<double>(now));
            value = obj;
            root_[QStringLiteral("dictionary_entries")] = array;
            save();
            return true;
        }
    }
    QJsonObject obj;
    obj.insert(QStringLiteral("w"), trimmed);
    obj.insert(QStringLiteral("on"), true);
    obj.insert(QStringLiteral("t"), static_cast<double>(now));
    array.append(obj);
    root_[QStringLiteral("dictionary_entries")] = array;
    save();
    return true;
}

bool LocalStore::remove_dictionary_word(const QString& word)
{
    QString trimmed;
    if (!dictionary_word_valid(word, trimmed)) {
        return false;
    }
    QMutexLocker locker(&mutex_);
    QJsonArray array = read_array(QStringLiteral("dictionary_entries"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (QJsonValueRef value : array) {
        QJsonObject obj = value.toObject();
        if (json_string(obj, "w") == trimmed) {
            if (!obj.value(QStringLiteral("on")).toBool(true)) {
                return false;  // 本就不在册
            }
            obj.insert(QStringLiteral("on"), false);  // 墓碑保留行
            obj.insert(QStringLiteral("t"), static_cast<double>(now));
            value = obj;
            root_[QStringLiteral("dictionary_entries")] = array;
            save();
            return true;
        }
    }
    return false;
}

void LocalStore::save_dictionary_entries(
    const QVector<DictionaryEntry>& entries)
{
    QMutexLocker locker(&mutex_);
    QJsonArray array;
    for (const DictionaryEntry& e : entries) {
        QJsonObject obj;
        obj.insert(QStringLiteral("w"), e.word);
        obj.insert(QStringLiteral("on"), e.present);
        obj.insert(QStringLiteral("t"), static_cast<double>(e.updated_at));
        array.append(obj);
    }
    root_[QStringLiteral("dictionary_entries")] = array;
    save();
}

// ---- 常用语（UI-SYNC-004）：id 跨修改稳定，删除留墓碑 ----

namespace {

bool phrase_text_valid(const QString& raw, QString& trimmed)
{
    trimmed = raw.trimmed();
    return !trimmed.isEmpty() && trimmed.size() <= 256;
}

QString make_phrase_id()
{
    static quint64 counter = 0;
    return QStringLiteral("ph_%1_%2")
        .arg(QDateTime::currentMSecsSinceEpoch())
        .arg(++counter);
}

QJsonObject phrase_to_json(const PhraseEntry& e)
{
    QJsonObject obj;
    obj.insert(QStringLiteral("id"), e.id);
    obj.insert(QStringLiteral("text"), e.text);
    obj.insert(QStringLiteral("on"), e.present);
    obj.insert(QStringLiteral("t"), static_cast<double>(e.updated_at));
    return obj;
}

PhraseEntry phrase_from_json(const QJsonObject& obj)
{
    PhraseEntry e;
    e.id = json_string(obj, "id");
    e.text = json_string(obj, "text");
    e.present = obj.value(QStringLiteral("on")).toBool(true);
    e.updated_at = json_epoch(obj, "t");
    return e;
}

} // namespace

QVector<PhraseEntry> LocalStore::phrase_entries() const
{
    QMutexLocker locker(&mutex_);
    QVector<PhraseEntry> out;
    for (const QJsonValue& value :
         read_array(QStringLiteral("phrase_entries"))) {
        out.append(phrase_from_json(value.toObject()));
    }
    return out;
}

QStringList LocalStore::phrases() const
{
    QMutexLocker locker(&mutex_);
    QStringList texts;
    for (const QJsonValue& value :
         read_array(QStringLiteral("phrase_entries"))) {
        const PhraseEntry e = phrase_from_json(value.toObject());
        if (e.present) {
            texts << e.text;
        }
    }
    return texts;
}

QString LocalStore::add_phrase(const QString& text)
{
    QString trimmed;
    if (!phrase_text_valid(text, trimmed)) {
        return {};
    }
    QMutexLocker locker(&mutex_);
    QJsonArray array = read_array(QStringLiteral("phrase_entries"));
    PhraseEntry e;
    e.id = make_phrase_id();
    e.text = trimmed;
    e.present = true;
    e.updated_at = QDateTime::currentMSecsSinceEpoch();
    array.append(phrase_to_json(e));
    root_[QStringLiteral("phrase_entries")] = array;
    save();
    return e.id;
}

bool LocalStore::modify_phrase(const QString& id, const QString& text)
{
    QString trimmed;
    if (!phrase_text_valid(text, trimmed) || id.isEmpty()) {
        return false;
    }
    QMutexLocker locker(&mutex_);
    QJsonArray array = read_array(QStringLiteral("phrase_entries"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (QJsonValueRef value : array) {
        QJsonObject obj = value.toObject();
        if (json_string(obj, "id") == id) {
            if (!obj.value(QStringLiteral("on")).toBool(true)) {
                return false;  // 已删不可改（先复活再改）
            }
            obj.insert(QStringLiteral("text"), trimmed);
            obj.insert(QStringLiteral("t"), static_cast<double>(now));
            value = obj;
            root_[QStringLiteral("phrase_entries")] = array;
            save();
            return true;
        }
    }
    return false;
}

bool LocalStore::remove_phrase(const QString& id)
{
    if (id.isEmpty()) {
        return false;
    }
    QMutexLocker locker(&mutex_);
    QJsonArray array = read_array(QStringLiteral("phrase_entries"));
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    for (QJsonValueRef value : array) {
        QJsonObject obj = value.toObject();
        if (json_string(obj, "id") == id) {
            if (!obj.value(QStringLiteral("on")).toBool(true)) {
                return false;  // 本就不在册
            }
            obj.insert(QStringLiteral("on"), false);  // 墓碑保留行
            obj.insert(QStringLiteral("t"), static_cast<double>(now));
            value = obj;
            root_[QStringLiteral("phrase_entries")] = array;
            save();
            return true;
        }
    }
    return false;
}

void LocalStore::save_phrase_entries(const QVector<PhraseEntry>& entries)
{
    QMutexLocker locker(&mutex_);
    QJsonArray array;
    for (const PhraseEntry& e : entries) {
        array.append(phrase_to_json(e));
    }
    root_[QStringLiteral("phrase_entries")] = array;
    save();
}

} // namespace falcon::desktop
