#include <falcon/http/stream_reader.hpp>

#include <gtest/gtest.h>

#include <string>

namespace {

using falcon::protocols::http::StreamReader;

TEST(HttpStreamReaderTest, ReadsUnknownLengthChunksInOrderUntilEof) {
    std::string output;
    StreamReader reader([&output](const std::uint8_t* data, std::size_t size) {
        output.append(reinterpret_cast<const char*>(data), size);
        return true;
    });

    const std::string first = "stream ";
    const std::string second = "without ";
    const std::string third = "content length";
    EXPECT_EQ(reader.consume(first.data(), first.size()), first.size());
    EXPECT_EQ(reader.consume(second.data(), second.size()), second.size());
    EXPECT_EQ(reader.consume(third.data(), third.size()), third.size());
    EXPECT_EQ(reader.bytes_read(), first.size() + second.size() + third.size());
    EXPECT_TRUE(reader.finish());  // transport EOF is the only completion signal
    EXPECT_EQ(output, "stream without content length");
    EXPECT_TRUE(reader.finished());
    EXPECT_EQ(reader.consume(first.data(), first.size()), 0U);
}

TEST(HttpStreamReaderTest, CancellationStopsFurtherSinkCallbacks) {
    std::string output;
    bool cancelled = false;
    std::size_t sink_calls = 0;
    StreamReader reader(
        [&output, &sink_calls](const std::uint8_t* data, std::size_t size) {
            ++sink_calls;
            output.append(reinterpret_cast<const char*>(data), size);
            return true;
        },
        [&cancelled] { return cancelled; });

    const std::string first = "accepted";
    const std::string after_cancel = "must not be written";
    EXPECT_EQ(reader.consume(first.data(), first.size()), first.size());
    cancelled = true;
    EXPECT_EQ(reader.consume(after_cancel.data(), after_cancel.size()), 0U);
    EXPECT_TRUE(reader.cancelled());
    EXPECT_FALSE(reader.finish());
    EXPECT_EQ(sink_calls, 1U);
    EXPECT_EQ(output, "accepted");
}

}  // namespace
