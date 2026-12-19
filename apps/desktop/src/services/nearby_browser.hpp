#pragma once

#include <QObject>
#include <QHostAddress>
#include <QMap>
#include <QNetworkInterface>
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

    bool operator==(const NearbyDevice& other) const
    {
        return instance == other.instance && name == other.name && platform == other.platform &&
               addresses == other.addresses && channel == other.channel && compatible == other.compatible;
    }
};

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
