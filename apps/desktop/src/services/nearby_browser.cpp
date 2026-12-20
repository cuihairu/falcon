#include "nearby_browser.hpp"

#include <falcon/connects/discovery.hpp>
#include <QNetworkDatagram>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUdpSocket>
#include <QVariant>
#include <QtEndian>
#include <algorithm>
#include <cstring>
#include <utility>

namespace falcon::desktop {
namespace {
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
constexpr quint16 mdnsPort = 5353;
constexpr quint16 localSendPort = 53317;
constexpr int A = 1, PTR = 12, TXT = 16, AAAA = 28, SRV = 33;
const QByteArray service = "_falcon._tcp.local";
const QList<QByteArray> storageServices{
    "_smb._tcp.local", "_webdav._tcp.local", "_sftp-ssh._tcp.local", "_afpovertcp._tcp.local"};
const QHostAddress ipv4Group("224.0.0.251");
const QHostAddress ipv6Group("ff02::fb");
const QHostAddress localSendGroup("224.0.0.167");

quint16 word(const QByteArray& data, int offset)
{
    return qFromBigEndian<quint16>(data.constData() + offset);
}

// Labels containing dots are legal DNS-SD names. Keep label boundaries intact
// by using the DNS wire format internally, including when following pointers.
bool read_name(const QByteArray& data, int& pos, QByteArray& name)
{
    int at = pos;
    int resume = -1;
    name.clear();
    for (int hops = 0; hops < 128 && at < data.size(); ++hops) {
        const auto length = quint8(data.at(at++));
        if (!length) {
            pos = resume < 0 ? at : resume;
            name.append(char(0));
            name = name.toLower();
            return true;
        }
        if ((length & 0xc0) == 0xc0) {
            if (at >= data.size()) return false;
            const int offset = ((length & 63) << 8) | quint8(data.at(at++));
            if (offset < 12 || offset >= at - 2) return false;
            if (resume == -1) resume = at;
            at = offset;
            continue;
        }
        if (length > 63 || at + length > data.size() || name.size() + length + 2 > 255) return false;
        name.append(char(length));
        name.append(data.constData() + at, length);
        at += length;
    }
    return false;
}

QByteArray wire(const QByteArray& domain)
{
    QByteArray result;
    for (const auto& label : domain.split('.')) {
        result.append(char(label.size()));
        result.append(label);
    }
    result.append(char(0));
    return result;
}

const auto serviceName = wire(service);
const auto storageServiceNames = [] {
    QList<QByteArray> result;
    for (const auto& value : storageServices) result.append(wire(value));
    return result;
}();
const auto localSuffix = wire("local");

int service_index(const QByteArray& name)
{
    if (name == serviceName) return 0;
    for (int i = 0; i < storageServiceNames.size(); ++i)
        if (name == storageServiceNames[i]) return i + 1;
    return -1;
}

bool instance_name(const QByteArray& name)
{
    if (name.size() <= serviceName.size()) return false;
    if (name.endsWith(serviceName)) return true;
    return std::any_of(storageServiceNames.cbegin(), storageServiceNames.cend(),
                       [&](const auto& value) { return name.endsWith(value); });
}

QString display_text(const QByteArray& value)
{
    QString result;
    for (auto ch : QString::fromUtf8(value.left(192))) {
        if (ch.isPrint() && ch.category() != QChar::Other_Format) result += ch;
        if (result.size() >= 48) break;
    }
    return result.simplified();
}

QStringList signature(const QNetworkInterface& interface)
{
    QStringList addresses;
    for (const auto& entry : interface.addressEntries())
        addresses.append(entry.ip().toString() + "/" + QString::number(entry.prefixLength()));
    addresses.sort();
    return {interface.name(), interface.hardwareAddress(), addresses.join(',')};
}
} // namespace

void NearbyCache::reset(int index)
{
    interface_index_ = index;
    records_.clear();
}

void NearbyCache::prune(Time now)
{
    records_.removeIf([now](const Record& record) { return record.expires <= now; });
}

bool NearbyCache::ingest(const QByteArray& packet, int index, Time now)
{
    if (!index || index != interface_index_ || packet.size() < 12 || packet.size() > 9000 ||
        (word(packet, 2) & 0xf80f) != 0x8000) return false;
    const int questions = word(packet, 4);
    const int count = word(packet, 6) + word(packet, 8) + word(packet, 10);
    if (questions > 64 || count > 256) return false;
    int pos = 12;
    QByteArray name;
    for (int i = 0; i < questions; ++i) {
        if (!read_name(packet, pos, name) || pos + 4 > packet.size()) return false;
        pos += 4;
    }
    QList<Record> batch;
    for (int i = 0; i < count; ++i) {
        Record r;
        if (!read_name(packet, pos, r.owner) || pos + 10 > packet.size()) return false;
        r.type = word(packet, pos);
        const auto klass = word(packet, pos + 2);
        r.flush = (klass & 0x8000) && r.type != PTR;
        const auto ttl = qFromBigEndian<quint32>(packet.constData() + pos + 4);
        r.expires = now + std::chrono::seconds(std::min(ttl, quint32(120)));
        const int length = word(packet, pos + 8);
        pos += 10;
        const int end = pos + length;
        if (end > packet.size()) return false;
        int cursor = pos;
        pos = end;
        if ((klass & 0x7fff) != 1) continue;
        if (r.type == PTR && service_index(r.owner) >= 0) {
            if (!read_name(packet, cursor, r.target) || cursor != end) return false;
            if (!instance_name(r.target)) continue;
        } else if (r.type == SRV && instance_name(r.owner)) {
            if (length < 7) return false;
            r.port = word(packet, cursor + 4);
            cursor += 6;
            if (!read_name(packet, cursor, r.target) || cursor != end) return false;
            if (!r.port || !r.target.endsWith(localSuffix)) continue;
        } else if (r.type == TXT && instance_name(r.owner)) {
            if (length > 1300) continue;
            while (cursor < end) {
                const int size = quint8(packet.at(cursor++));
                if (cursor + size > end) return false;
                const auto attr = packet.mid(cursor, size);
                cursor += size;
                const int equals = attr.indexOf('=');
                if (equals <= 0) continue;
                const auto key = attr.left(equals).toLower();
                if ((key == "name" || key == "platform" || key == "v") && !r.attributes.contains(key))
                    r.attributes.insert(key, attr.mid(equals + 1));
            }
        } else if (r.owner.endsWith(localSuffix) && ((r.type == A && length == 4) ||
                                                     (r.type == AAAA && length == 16))) {
            r.target = packet.mid(cursor, length);
        } else continue;
        batch.append(r);
    }
    if (batch.isEmpty()) return false;
    prune(now);
    // Ignore unrelated mDNS answers, including unrelated host addresses.
    QList<QByteArray> hosts;
    for (const auto& r : std::as_const(records_)) if (r.type == SRV) hosts.append(r.target);
    for (const auto& r : std::as_const(batch)) if (r.type == SRV) hosts.append(r.target);
    QList<QByteArray> flushed;
    for (const auto& r : std::as_const(batch)) {
        if ((r.type == A || r.type == AAAA) && !hosts.contains(r.owner)) continue;
        const auto key = r.owner + char(r.type);
        const bool replace = r.expires > now && r.flush && !flushed.contains(key);
        if (replace) flushed.append(key);
        records_.removeIf([&](const Record& old) {
            if (old.owner != r.owner || old.type != r.type) return false;
            return replace || r.type == TXT || r.type == SRV || old.target == r.target;
        });
        if (r.expires > now && records_.size() < 512) records_.append(r);
    }
    return true;
}

QList<NearbyDevice> NearbyCache::devices(Time now)
{
    prune(now);
    QList<NearbyDevice> result;
    for (const auto& ptr : std::as_const(records_)) {
        if (ptr.type != PTR) continue;
        NearbyDevice item;
        item.instance = QString::fromLatin1(ptr.target.toHex());
        const int announced_service = service_index(ptr.owner);
        item.channel = announced_service == 0 ? QStringLiteral("Falcon") : QStringLiteral("网络存储");
        if (announced_service > 0 && announced_service <= storageServices.size())
            item.service_types.insert(QString::fromLatin1(storageServices[announced_service - 1]));
        const Record* srv = nullptr;
        for (const auto& record : std::as_const(records_)) {
            if (record.owner != ptr.target) continue;
            if (record.type == SRV) srv = &record;
            if (record.type == TXT) {
                item.name = display_text(record.attributes.value("name"));
                item.platform = display_text(record.attributes.value("platform"));
                item.compatible = record.attributes.value("v", "1") == "1";
            }
        }
        if (!srv) continue;
        // Never treat a service name or address as a trusted identity. Each
        // instance has a separate, anonymous DLC-072 directory until pairing.
        falcon::connects::CandidateDirectory candidates(120s);
        for (const auto& r : std::as_const(records_)) {
            if (r.owner != srv->target || (r.type != A && r.type != AAAA)) continue;
            QHostAddress address;
            if (r.type == A) address.setAddress(qFromBigEndian<quint32>(r.target.constData()));
            else {
                Q_IPV6ADDR bytes{};
                std::memcpy(bytes.c, r.target.constData(), 16);
                address.setAddress(bytes);
                if (address.isLinkLocal()) address.setScopeId(QString::number(interface_index_));
            }
            if (address.isMulticast() || address.isLoopback() || address.isNull() ||
                address == QHostAddress::AnyIPv4 || address == QHostAddress::AnyIPv6 ||
                address == QHostAddress::Broadcast) continue;
            const auto host = r.type == A ? address.toString() : "[" + address.toString() + "]";
            candidates.announce({}, (host + ":" + QString::number(srv->port)).toStdString(), now);
        }
        for (const auto& endpoint : candidates.candidates_for({}, now))
            item.addresses.append(QString::fromStdString(endpoint.address));
        if (item.addresses.isEmpty()) continue;
        item.addresses.sort();
        result.append(item);
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.instance < b.instance; });
    return result;
}

QList<QByteArray> NearbyCache::questions(Time now)
{
    prune(now);
    QList<QByteArray> packets;
    auto ask = [&](const QByteArray& domain, int type) {
        if (packets.size() >= 32) return;
        QByteArray packet(12, 0);
        packet[5] = 1;
        packet.append(domain);
        packet.append(char(0)).append(char(type)).append(char(0)).append(char(1));
        if (!packets.contains(packet)) packets.append(packet);
    };
    ask(serviceName, PTR);
    for (const auto& storage : storageServiceNames) ask(storage, PTR);
    for (const auto& ptr : std::as_const(records_)) {
        if (ptr.type != PTR) continue;
        QByteArray host;
        bool text = false;
        for (const auto& r : std::as_const(records_)) {
            if (r.owner != ptr.target) continue;
            if (r.type == SRV) host = r.target;
            if (r.type == TXT) text = true;
        }
        if (host.isEmpty()) ask(ptr.target, SRV);
        if (!text) ask(ptr.target, TXT);
        if (!host.isEmpty()) {
            const bool has_address = std::any_of(records_.cbegin(), records_.cend(), [&](const Record& r) {
                return r.owner == host && (r.type == A || r.type == AAAA);
            });
            if (!has_address) { ask(host, A); ask(host, AAAA); }
        }
    }
    return packets;
}

NearbyBrowser::NearbyBrowser(QObject* parent) : QObject(parent)
{
    timer_.setInterval(1000);
    connect(&timer_, &QTimer::timeout, this, &NearbyBrowser::tick);
}

QList<QNetworkInterface> NearbyBrowser::interfaces()
{
    auto all = QNetworkInterface::allInterfaces();
    all.removeIf([](const QNetworkInterface& net) {
        const auto flags = net.flags();
        return !(flags & QNetworkInterface::IsUp) || !(flags & QNetworkInterface::IsRunning) ||
               !(flags & QNetworkInterface::CanMulticast) || (flags & QNetworkInterface::IsLoopBack) ||
               net.addressEntries().isEmpty();
    });
    return all;
}

void NearbyBrowser::stop()
{
    timer_.stop();
    for (auto* socket : std::as_const(sockets_)) {
        socket->close();
        socket->deleteLater();
    }
    sockets_.clear();
    if (localsend_socket_) {
        localsend_socket_->close();
        localsend_socket_->deleteLater();
        localsend_socket_ = nullptr;
    }
    cache_.reset(0);
    devices_.clear();
    localsend_devices_.clear();
    localsend_seen_.clear();
    interface_ = {};
    status_.clear();
    resolve_pending_ = false;
    last_query_ = {};
    emit changed();
}

void NearbyBrowser::start(const QNetworkInterface& net)
{
    stop();
    if (!net.isValid()) {
        status_ = tr("没有可用的局域网接口");
        emit changed();
        return;
    }
    interface_ = net;
    fingerprint_ = signature(net);
    cache_.reset(net.index());
    for (bool ipv6 : {false, true}) {
        const auto addresses = net.addressEntries();
        if (std::none_of(addresses.cbegin(), addresses.cend(), [ipv6](const auto& entry) {
            return entry.ip().protocol() == (ipv6 ? QAbstractSocket::IPv6Protocol : QAbstractSocket::IPv4Protocol);
        })) continue;
        auto* socket = new QUdpSocket(this);
        if (!socket->bind(QHostAddress(ipv6 ? QHostAddress::AnyIPv6 : QHostAddress::AnyIPv4),
                          mdnsPort, QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint) ||
            !socket->joinMulticastGroup(ipv6 ? ipv6Group : ipv4Group, net)) {
            socket->deleteLater();
            continue;
        }
        socket->setMulticastInterface(net);
        socket->setSocketOption(QAbstractSocket::MulticastTtlOption, 255);
        sockets_.append(socket);
        connect(socket, &QUdpSocket::readyRead, this, [this, socket] { receive(socket); });
    }
    // LocalSend announces candidates on a separate IPv4 multicast channel.
    // It is kept independent from Falcon discovery and never creates a trust
    // relationship or writes a paired device to LocalStore.
    auto* local = new QUdpSocket(this);
    if (local->bind(QHostAddress::AnyIPv4, localSendPort,
                    QUdpSocket::ShareAddress | QUdpSocket::ReuseAddressHint) &&
        local->joinMulticastGroup(localSendGroup, net)) {
        local->setMulticastInterface(net);
        localsend_socket_ = local;
        connect(local, &QUdpSocket::readyRead, this, [this] { update_localsend(); });
    } else {
        local->deleteLater();
    }
    if (sockets_.isEmpty()) {
        status_ = tr("无法加入 mDNS 组播，请检查网络权限");
    } else {
        timer_.start();
        send_questions();
    }
    emit changed();
}

void NearbyBrowser::refresh()
{
    if (timer_.isActive() && Clock::now() - last_query_ >= 1s) send_questions();
}

void NearbyBrowser::send_questions()
{
    last_query_ = Clock::now();
    const auto questions = cache_.questions(last_query_);
    bool sent = false;
    for (auto* socket : std::as_const(sockets_)) {
        const auto& dest = socket->localAddress().protocol() == QAbstractSocket::IPv6Protocol ? ipv6Group : ipv4Group;
        for (const auto& question : questions) {
            QNetworkDatagram datagram(question, dest, mdnsPort);
            datagram.setInterfaceIndex(interface_.index());
            sent |= socket->writeDatagram(datagram) == question.size();
        }
    }
    const auto next = sent ? tr("正在浏览局域网 · 本机已隐藏") : tr("无法发送发现请求，请检查网络");
    if (next != status_) { status_ = next; emit changed(); }
}

void NearbyBrowser::receive(QUdpSocket* socket)
{
    if (!sockets_.contains(socket)) return;
    // Limit work per event turn, even on a busy multicast segment.
    for (int i = 0; i < 32 && socket->hasPendingDatagrams(); ++i) {
        const auto datagram = socket->receiveDatagram(9001);
        if (datagram.senderPort() != mdnsPort || (datagram.interfaceIndex() &&
            datagram.interfaceIndex() != unsigned(interface_.index()))) continue;
        if (!datagram.interfaceIndex()) {
            const auto entries = interface_.addressEntries();
            if (std::none_of(entries.cbegin(), entries.cend(), [&](const auto& entry) {
                return entry.prefixLength() > 0 && datagram.senderAddress().isInSubnet(entry.ip(), entry.prefixLength());
            })) continue;
        }
        if (cache_.ingest(datagram.data(), interface_.index(), Clock::now())) resolve_pending_ = true;
    }
    if (socket->hasPendingDatagrams())
        QTimer::singleShot(0, socket, [this, socket] { receive(socket); });
}

void NearbyBrowser::update_devices()
{
    const auto next = cache_.devices(Clock::now());
    if (next == devices_) return;
    devices_ = next;
    emit changed();
}

void NearbyBrowser::update_localsend()
{
    if (!localsend_socket_) return;
    const auto now = Clock::now();
    for (int i = 0; i < 32 && localsend_socket_->hasPendingDatagrams(); ++i) {
        const auto datagram = localsend_socket_->receiveDatagram(4096);
        if (datagram.senderPort() != localSendPort || datagram.senderAddress().protocol() != QAbstractSocket::IPv4Protocol)
            continue;
        // LocalSend sends an HTTP POST to the multicast endpoint. Accept the
        // JSON body while ignoring the transport headers and any malformed
        // announcement from another service on the shared multicast group.
        const auto payload = datagram.data();
        const auto separator = payload.indexOf("\r\n\r\n");
        const auto body = separator >= 0 ? payload.mid(separator + 4) : payload;
        const auto document = QJsonDocument::fromJson(body);
        if (!document.isObject()) continue;
        const auto object = document.object();
        const auto alias = object.value(QStringLiteral("alias")).toString().trimmed();
        const auto fingerprint = object.value(QStringLiteral("fingerprint")).toString().trimmed();
        const auto port = object.value(QStringLiteral("port")).toInt();
        if (alias.isEmpty() || fingerprint.isEmpty() || port < 1 || port > 65535) continue;
        const auto address = datagram.senderAddress().toString() + ":" + QString::number(port);
        const auto instance = QStringLiteral("localsend:") + fingerprint;
        localsend_seen_[instance] = now;
        auto found = std::find_if(localsend_devices_.begin(), localsend_devices_.end(),
                                  [&](const NearbyDevice& item) { return item.instance == instance; });
        NearbyDevice device;
        device.instance = instance;
        device.name = alias.left(80);
        device.platform = object.value(QStringLiteral("deviceModel")).toString().trimmed().left(80);
        if (device.platform.isEmpty())
            device.platform = object.value(QStringLiteral("deviceType")).toString().trimmed().left(80);
        device.addresses = {address};
        device.channel = QStringLiteral("LocalSend");
        // LocalSend announces version ("2.0") and transport protocol
        // ("http"/"https") separately. Keep both: version gates compatibility,
        // transport protocol gates whether Falcon can verify the endpoint.
        const auto version = object.value(QStringLiteral("version")).toString().trimmed();
        device.compatible = version.isEmpty() || version == QStringLiteral("2.0") ||
                            version.startsWith(QStringLiteral("2."));
        device.localsend_protocol =
            object.value(QStringLiteral("protocol")).toString().trimmed().left(16);
        device.localsend_fingerprint = fingerprint.left(160);
        if (found == localsend_devices_.end()) localsend_devices_.append(device);
        else *found = device;
    }
    // LocalSend has no goodbye packet. A short lease prevents stale rows when
    // a phone leaves Wi-Fi without coupling its temporary fingerprint to Falcon.
    localsend_devices_.removeIf([this, now](const NearbyDevice& item) {
        const auto seen = localsend_seen_.value(item.instance);
        return seen.time_since_epoch().count() == 0 || now - seen > 12s;
    });
    for (auto it = localsend_seen_.begin(); it != localsend_seen_.end();) {
        if (now - it.value() > 12s) it = localsend_seen_.erase(it);
        else ++it;
    }
    emit changed();
}

void NearbyBrowser::tick()
{
    const auto net = QNetworkInterface::interfaceFromIndex(interface_.index());
    if (!net.isValid() || !(net.flags() & QNetworkInterface::IsRunning) || signature(net) != fingerprint_) {
        stop();
        status_ = tr("网络已更改，请重新选择接口");
        emit changed();
        return;
    }
    update_devices();
    update_localsend();
    const auto elapsed = Clock::now() - last_query_;
    if (elapsed >= 30s || (resolve_pending_ && elapsed >= 2s)) {
        const bool query = elapsed >= 30s || cache_.questions(Clock::now()).size() > 1;
        resolve_pending_ = false;
        if (query) send_questions();
    }
}
} // namespace falcon::desktop
