#include <falcon/http/range_reader.hpp>

#include <gtest/gtest.h>

#include <string>

namespace {

using falcon::protocols::http::ByteRange;
using falcon::protocols::http::RangeReadFailure;
using falcon::protocols::http::RangeReader;

void header(RangeReader& reader, const std::string& line) {
    EXPECT_EQ(reader.consume_header(line.data(), line.size()), line.size());
}

void valid_response_headers(RangeReader& reader, const std::string& content_range) {
    header(reader, "HTTP/1.1 206 Partial Content\r\n");
    header(reader, "Content-Range: " + content_range + "\r\n");
    header(reader, "\r\n");
}

TEST(HttpRangeReaderTest, ConvertsHalfOpenRangesToHttpInclusiveForm) {
    EXPECT_TRUE((ByteRange{0, 10}.valid(10)));
    EXPECT_EQ((ByteRange{0, 10}.curl_spec()), "0-9");
    EXPECT_EQ((ByteRange{8, 17}.curl_spec()), "8-16");
    EXPECT_FALSE((ByteRange{10, 10}.valid(10)));
    EXPECT_FALSE((ByteRange{0, 11}.valid(10)));
}

TEST(HttpRangeReaderTest, AcceptsExact206AndWritesOnlyRequestedBytes) {
    std::string output;
    RangeReader reader({2, 6}, 10,
        [&output](const std::uint8_t* data, std::size_t size) {
            output.append(reinterpret_cast<const char*>(data), size);
            return true;
        });
    valid_response_headers(reader, "bytes 2-5/10");
    const std::string body = "2345";
    EXPECT_EQ(reader.consume(body.data(), body.size()), body.size());
    EXPECT_TRUE(reader.finish());
    EXPECT_EQ(output, body);
}

TEST(HttpRangeReaderTest, RejectsWrongRangeAndOutOfBounds206BeforeWriting) {
    for (const auto& content_range : {"bytes 1-4/10", "bytes 2-6/10",
                                      "bytes 2-5/5", "bytes 2-5/11"}) {
        std::string output;
        RangeReader reader({2, 6}, 10,
            [&output](const std::uint8_t* data, std::size_t size) {
                output.append(reinterpret_cast<const char*>(data), size);
                return true;
            });
        valid_response_headers(reader, content_range);
        const std::string body = "2345";
        EXPECT_EQ(reader.consume(body.data(), body.size()), body.size());
        EXPECT_FALSE(reader.finish()) << content_range;
        EXPECT_TRUE(output.empty()) << content_range;
        EXPECT_NE(reader.failure(), RangeReadFailure::None);
    }
}

TEST(HttpRangeReaderTest, RejectsTruncatedOrOverlongBodies) {
    std::string output;
    RangeReader short_reader({0, 4}, 10,
        [&output](const std::uint8_t* data, std::size_t size) {
            output.append(reinterpret_cast<const char*>(data), size);
            return true;
        });
    valid_response_headers(short_reader, "bytes 0-3/10");
    EXPECT_EQ(short_reader.consume("ab", 2), 2U);
    EXPECT_FALSE(short_reader.finish());
    EXPECT_EQ(short_reader.failure(), RangeReadFailure::BodyLengthMismatch);

    std::string overlong_output;
    RangeReader overlong({0, 4}, 10,
        [&overlong_output](const std::uint8_t* data, std::size_t size) {
            overlong_output.append(reinterpret_cast<const char*>(data), size);
            return true;
        });
    valid_response_headers(overlong, "bytes 0-3/10");
    EXPECT_EQ(overlong.consume("abcde", 5), 5U);
    EXPECT_FALSE(overlong.finish());
    EXPECT_EQ(overlong.failure(), RangeReadFailure::BodyLengthMismatch);
    EXPECT_TRUE(overlong_output.empty());
}

TEST(HttpRangeReaderTest, ResumeReceiving200DoesNotAppendBody) {
    std::string output = "old-prefix";
    RangeReader reader({10, 20}, 30,
        [&output](const std::uint8_t* data, std::size_t size) {
            output.append(reinterpret_cast<const char*>(data), size);
            return true;
        });
    header(reader, "HTTP/1.1 200 OK\r\n");
    header(reader, "Content-Length: 30\r\n");
    header(reader, "\r\n");
    const std::string body = "full-response-body";
    EXPECT_EQ(reader.consume(body.data(), body.size()), body.size());
    EXPECT_FALSE(reader.finish());
    EXPECT_EQ(reader.failure(), RangeReadFailure::StatusNotPartial);
    EXPECT_EQ(output, "old-prefix");
}

}  // namespace
