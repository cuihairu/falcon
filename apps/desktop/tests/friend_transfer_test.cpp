/**
 * @file friend_transfer_test.cpp
 * @brief Friend -> paired receiver join regression (todo UI-SOC-002)
 *
 * Pins the semantics the friend "send file" action relies on: the friend row
 * preselects a receiver for the real device-transfer pipeline by matching the
 * friend's device id first and the display name only as a fallback. An id
 * match must never be redirected to a name-matching candidate that happens to
 * come first, and an unmatched friend must resolve to nothing (pair first)
 * rather than guessing a target.
 */

#include "services/friend_transfer.hpp"

#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

ReceiverCandidate candidate(const char* id, const char* name) {
    return ReceiverCandidate{QString::fromUtf8(id), QString::fromUtf8(name)};
}

TEST(FriendTransferMatch, ExactIdWinsOverName) {
    const QVector<ReceiverCandidate> devices{
        candidate("dev-other", "Alice Laptop"),
        candidate("dev-alice", "Alice Phone"),
    };
    // Friend id matches the SECOND candidate; the first shares the name.
    EXPECT_EQ(match_paired_receiver("dev-alice", "Alice Laptop", devices),
              QStringLiteral("dev-alice"));
}

TEST(FriendTransferMatch, NameIsOnlyAFallback) {
    const QVector<ReceiverCandidate> devices{
        candidate("dev-1", "Bob Desktop"),
        candidate("dev-2", "Carol Desktop"),
    };
    EXPECT_EQ(match_paired_receiver("friend-without-device-id", "Carol Desktop",
                                    devices),
              QStringLiteral("dev-2"));
}

TEST(FriendTransferMatch, UnmatchedFriendResolvesToNothing) {
    const QVector<ReceiverCandidate> devices{
        candidate("dev-1", "Bob Desktop"),
    };
    EXPECT_TRUE(match_paired_receiver("friend-x", "Dave Laptop", devices)
                    .isEmpty());
    // An empty friend identity must never select the first device.
    EXPECT_TRUE(match_paired_receiver(QString(), QString(), devices).isEmpty());
}

TEST(FriendTransferMatch, EmptyCandidateListIsSafe) {
    EXPECT_TRUE(match_paired_receiver("a", "b", {}).isEmpty());
}

TEST(FriendTransferMatch, IdMatchWorksWithoutAFriendName) {
    const QVector<ReceiverCandidate> devices{candidate("dev-9", "Anything")};
    EXPECT_EQ(match_paired_receiver("dev-9", QString(), devices),
              QStringLiteral("dev-9"));
}

} // namespace
} // namespace falcon::desktop
