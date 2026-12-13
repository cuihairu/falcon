#pragma once

#include <QString>
#include <QVector>
#include <QtGlobal>

namespace falcon::desktop {

/// Daemon device candidate projected for the target picker.
struct DevicePickRow {
    QString id;      ///< Paired peer device identifier.
    QString name;    ///< Display name shown in the picker.
    bool online = false; ///< Online probe result; offline devices remain visible.
    QString reason;  ///< Probe failure detail for an offline device.
};

/// Daemon transfer record projected for the download page.
struct DeviceTransferSnapshot {
    QString id;         ///< Transfer identifier shared by both peers.
    QString device_id;  ///< Peer device identifier.
    QString direction;  ///< send or receive.
    QString name;       ///< Transfer file name.
    QString status;     ///< Queued, active, or terminal transfer state.
    QString reason;     ///< Machine-readable failure or refusal reason.
    quint64 size = 0;   ///< Total transfer size in bytes.
    quint64 transferred = 0; ///< Bytes already transferred.
};

} // namespace falcon::desktop
