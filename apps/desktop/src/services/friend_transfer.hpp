/**
 * @file friend_transfer.hpp
 * @brief Friend row -> paired receiver resolution (todo UI-SOC-002)
 *
 * The friends list sends files through the same device-transfer pipeline the
 * airdrop page uses: the friend row's "send file" action jumps to the airdrop
 * page with the receiver preselected. Friends come from the account service
 * while receivers are locally paired devices, so the two are joined by device
 * id first and display name second. Keeping this join a pure function lets
 * the semantics be pinned by tests (exact id wins, name is only a fallback,
 * unmatched means "pair first" - never a guessed target).
 *
 * @author Falcon Team
 * @date 2026-12-26
 */

#pragma once

#include <QString>
#include <QVector>

namespace falcon::desktop {

/// One locally paired device, reduced to what the join needs.
struct ReceiverCandidate {
    QString id;
    QString name;
};

/// Device id to preselect for a friend row, or empty when the friend has no
/// locally paired device. An exact id match wins over a name match; a
/// non-matching name never selects a different device.
QString match_paired_receiver(const QString& friend_id,
                              const QString& friend_name,
                              const QVector<ReceiverCandidate>& candidates);

} // namespace falcon::desktop
