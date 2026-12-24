#pragma once

#include <QObject>
#include <QHostAddress>
#include <QMap>
#include <QNetworkInterface>
#include <QSet>
#include <QTimer>
#include <chrono>

class QUdpSocket;

namespace falcon::desktop {

struct NearbyDevice {
    QString instance;
    QString name;
    QString platform;
    QStringList addresses;
    bool compatible = true;
    QString channel = QStringLiteral("Falcon");
    // DNS-SD service types behind this candidate. A storage candidate is not
    // paired identity and never grants task dispatch capability.
    QSet<QString> service_types;
    // LocalSend v2 announcement fields. The sender uses the announced scheme
    // and leaves HTTPS verification to QNetworkAccessManager.
    QString localsend_protocol;
    QString localsend_fingerprint;

    bool operator==(const NearbyDevice& other) const
    {
        return instance == other.instance && name == other.name && platform == other.platform &&
               addresses == other.addresses && channel == other.channel && compatible == other.compatible &&
               service_types == other.service_types &&
               localsend_protocol == other.localsend_protocol &&
               localsend_fingerprint == other.localsend_fingerprint;
    }
};

/// Storage form values derived from an announced mDNS service. Empty protocol
/// means the candidate cannot be authenticated by the current storage stack.
struct DiscoveredStorageDraft {
    QString name;
    QString protocol;
    QString endpoint;
    QString service_type;
};

inline const QMap<QString, QPair<QString, QString>>& discovered_storage_protocol_map()
{
    static const QMap<QString, QPair<QString, QString>> map{
        {QStringLiteral("_smb._tcp.local"), {QStringLiteral("SMB"), QStringLiteral("smb://")}},
        {QStringLiteral("_webdav._tcp.local"), {QStringLiteral("WebDAV"), QStringLiteral("http://")}},
        {QStringLiteral("_sftp-ssh._tcp.local"), {QStringLiteral("SFTP"), QStringLiteral("sftp://")}},
        {QStringLiteral("_afpovertcp._tcp.local"), {QStringLiteral("AFP"), QStringLiteral("afp://")}},
    };
    return map;
}

inline DiscoveredStorageDraft discovered_storage_draft(const NearbyDevice& device)
{
    DiscoveredStorageDraft out;
    if (device.channel != QStringLiteral("网络存储")) return out;

    const auto& protocols = discovered_storage_protocol_map();
    for (const auto& service_type : device.service_types) {
        if (protocols.contains(service_type)) {
            out.service_type = service_type;
            break;
        }
    }
    if (out.service_type.isEmpty()) return out;

    const auto spec = protocols.value(out.service_type);
    out.name = device.name.isEmpty() ? QStringLiteral("网络存储") : device.name;
    out.protocol = spec.first;
    if (!device.addresses.isEmpty()) out.endpoint = spec.second + device.addresses.first();
    return out;
}

/// Storage protocols that may be pre-filled from discovery. FalconDaemon is
/// deliberately excluded: discovery must not create task dispatch capability.
inline bool is_discovered_storage_protocol(const QString& protocol)
{
    const auto& protocols = discovered_storage_protocol_map();
    for (auto it = protocols.cbegin(); it != protocols.cend(); ++it) {
        if (protocol.compare(it.value().first, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

// An interface-local DNS-SD cache. A service instance is not an authenticated
// peer. No account, pairing or persistent identity is read or written here.
class NearbyCache {
public:
    using Time = std::chrono::steady_clock::time_point;
    void reset(int interface_index);
    bool ingest(const QByteArray& packet, int interface_index, Time now);
    QList<NearbyDevice> devices(Time now);
    QList<QByteArray> questions(Time now);
private:
    struct Record {
        QByteArray owner;
        int type = 0;
        QByteArray target;
        quint16 port = 0;
        QMap<QByteArray, QByteArray> attributes;
        Time expires;
        bool flush = false;
    };
    void prune(Time now);
    int interface_index_ = 0;
    QList<Record> records_;
};

class NearbyBrowser final : public QObject {
    Q_OBJECT
public:
    explicit NearbyBrowser(QObject* parent = nullptr);
    void start(const QNetworkInterface& interface);
    void stop();
    void refresh();
    QList<NearbyDevice> devices() const { return devices_; }
    /// Test injection of discovered devices and triggers refresh (for UIP-035 tests, no network)
    void set_devices_for_test(const QList<NearbyDevice>& devices) { devices_ = devices; emit changed(); }
    QList<NearbyDevice> localsend_devices() const { return localsend_devices_; }
    bool active() const { return timer_.isActive(); }
    QString status() const { return status_; }
    static QList<QNetworkInterface> interfaces();
signals:
    void changed();
private:
    void receive(QUdpSocket* socket);
    void tick();
    void update_devices();
    void update_localsend();
    void send_questions();
    QTimer timer_;
    QNetworkInterface interface_;
    QStringList fingerprint_;
    QList<QUdpSocket*> sockets_;
    NearbyCache cache_;
    QList<NearbyDevice> devices_;
    QList<NearbyDevice> localsend_devices_;
    QMap<QString, NearbyCache::Time> localsend_seen_;
    QUdpSocket* localsend_socket_ = nullptr;
    QString status_;
    NearbyCache::Time last_query_{};
    bool resolve_pending_ = false;
};

} // namespace falcon::desktop
