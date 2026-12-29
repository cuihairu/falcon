/**
 * @file http_range_session_test.cpp
 * @brief MED-012 HTTP HEAD / Range session contract unit tests
 */

#include <falcon/media/http_range_session.hpp>

#include <gtest/gtest.h>

#include <limits>
#include <string>

namespace falcon::media {
namespace {

TEST(MediaHttpRangeSessionTest, RejectsMissingBaseUrlBeforeTransport) {
    MediaHttpSessionConfig config;
    MediaHttpRangeSession session(config);
    const auto head = session.head();
    EXPECT_FALSE(head.ok());
    EXPECT_EQ(head.status_code, 0);
    EXPECT_EQ(head.reason, "missing URL");
    const auto range = session.get_range({0, 64});
    EXPECT_EQ(range.status, MediaHttpStatus::InvalidResponse);
    EXPECT_EQ(range.reason, "invalid request");
    EXPECT_EQ(session.expired_session_count(), 0);
}

TEST(MediaHttpRangeSessionTest, RejectsZeroLengthAndOverflowRanges) {
    MediaHttpSessionConfig config;
    config.base_url = "http://127.0.0.1:1";
    MediaHttpRangeSession session(config);
    EXPECT_EQ(session.get_range({0, 0}).status,
              MediaHttpStatus::InvalidResponse);
    EXPECT_EQ(session.get_range({std::numeric_limits<std::uint64_t>::max(), 2})
                  .reason,
              "range overflow");
    EXPECT_EQ(session.expired_session_count(), 0);
}

TEST(MediaHttpRangeSessionTest, SessionIdCanBeUpdatedAndCountStartsClean) {
    MediaHttpSessionConfig config;
    config.base_url = "http://127.0.0.1:1";
    config.session_id = "initial";
    MediaHttpRangeSession session(config);
    EXPECT_EQ(session.session_id(), "initial");
    session.set_session_id("rotated");
    EXPECT_EQ(session.session_id(), "rotated");
    EXPECT_EQ(session.expired_session_count(), 0);
    EXPECT_FALSE(session.head().ok());
    EXPECT_EQ(session.expired_session_count(), 0);
}

} // namespace
} // namespace falcon::media
