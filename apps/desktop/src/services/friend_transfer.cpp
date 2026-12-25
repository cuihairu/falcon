/**
 * @file friend_transfer.cpp
 * @brief Friend -> paired receiver join (todo UI-SOC-002).
 */

#include "friend_transfer.hpp"

namespace falcon::desktop {

QString match_paired_receiver(const QString& friend_id,
                              const QString& friend_name,
                              const QVector<ReceiverCandidate>& candidates) {
    // Device id is authoritative: a friend whose id matches a paired device
    // must never be redirected to a different device that merely shares the
    // display name (the pre-NAS-014 single-pass loop could do exactly that
    // when the name-matching candidate came first).
    if (!friend_id.isEmpty()) {
        for (const ReceiverCandidate& candidate : candidates) {
            if (candidate.id == friend_id) return candidate.id;
        }
    }
    if (!friend_name.isEmpty()) {
        for (const ReceiverCandidate& candidate : candidates) {
            if (candidate.name == friend_name) return candidate.id;
        }
    }
    return {};
}

} // namespace falcon::desktop
