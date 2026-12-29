/**
 * @file download_target_test.cpp
 * @brief MOB-004 target lifecycle, staging and publication tests
 */

#include <falcon/download_target.hpp>

#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>

namespace falcon {
namespace {

struct TempRoot {
    std::filesystem::path path;
    explicit TempRoot(const std::string& name)
        : path(std::filesystem::temp_directory_path() /
               ("mob004-" + name + "-" +
                std::to_string(std::chrono::steady_clock::now()
                                   .time_since_epoch()
                                   .count()) +
                "-" + std::to_string(next_id()))) {
        std::filesystem::create_directories(path);
    }
    ~TempRoot() {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }

private:
    static std::uint64_t next_id() {
        static std::atomic<std::uint64_t> counter{0};
        return ++counter;
    }
};

std::string read_file(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

class MockHostAuthority final : public ITargetAuthority {
public:
    bool authorized = true;
    bool fail_first_publish = false;
    int publish_calls = 0;
    std::string published_bytes;
    std::filesystem::path last_staged_path;
    DownloadTarget last_target;

    [[nodiscard]] bool authorize(const DownloadTarget& target,
                                 std::string& reason_code) const override {
        if (!authorized) {
            reason_code = "authorization_revoked";
            return false;
        }
        switch (target.kind) {
            case DownloadTargetKind::AuthorizedUri:
                if (target.uri.empty() || target.authorization_token != "uri-token") {
                    reason_code = "invalid_uri_authorization";
                    return false;
                }
                return true;
            case DownloadTargetKind::FileDescriptor:
                if (target.file_descriptor < 0) {
                    reason_code = "invalid_descriptor";
                    return false;
                }
                return true;
            case DownloadTargetKind::FilePath:
                return !target.path.empty();
        }
        reason_code = "unknown_kind";
        return false;
    }

    [[nodiscard]] TargetCapabilities capabilities(
        const DownloadTarget& target) const override {
        if (target.kind == DownloadTargetKind::FilePath) {
            return {true, true, true};
        }
        return {false, false, true};
    }

    [[nodiscard]] std::filesystem::path staging_path(
        const DownloadTarget& target,
        const std::filesystem::path& staging_root) const override {
        return staging_root / ("host-stage-" +
                               std::to_string(target.kind == DownloadTargetKind::FilePath
                                                  ? 0
                                                  : target.kind == DownloadTargetKind::AuthorizedUri
                                                        ? 1
                                                        : 2) +
                               ".part");
    }

    DownloadPublishResult publish(const std::filesystem::path& staged_path,
                                  const DownloadTarget& target) override {
        ++publish_calls;
        last_staged_path = staged_path;
        last_target = target;
        if (fail_first_publish) {
            fail_first_publish = false;
            return {false, "publish_interrupted", "simulated host publish interruption"};
        }
        std::string reason;
        if (!authorize(target, reason)) {
            return {false, reason, "authorization lost at publish"};
        }
        published_bytes = read_file(staged_path);
        std::error_code ec;
        std::filesystem::remove(staged_path, ec);
        return {true, "published", "host publish succeeded"};
    }
};

TEST(DownloadTargetTest, PathTargetRandomStagingPublishesExactBytes) {
    TempRoot tmp("path-random");
    const std::filesystem::path staging = tmp.path / "private";
    const std::filesystem::path final_path = tmp.path / "out.bin";
    DefaultTargetAuthority authority;
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = final_path;
    target.expected_size = 8;

    auto creation = make_download_target_sink(target,
        std::make_shared<DefaultTargetAuthority>(), staging);
    ASSERT_NE(creation.sink, nullptr);
    EXPECT_EQ(creation.mode, TargetWriteMode::RandomAccess);
    const auto staged = authority.staging_path(target, staging);
    creation.sink->write_at(4, "efgh", 4);
    creation.sink->write_at(0, "abcd", 4);
    EXPECT_EQ(creation.sink->written_bytes(), 8u);
    EXPECT_FALSE(std::filesystem::exists(final_path));

    const auto published = creation.sink->publish();
    EXPECT_TRUE(published.ok) << published.reason_code;
    EXPECT_TRUE(creation.sink->is_published());
    EXPECT_EQ(read_file(final_path), "abcdefgh");
    EXPECT_FALSE(std::filesystem::exists(staged));
}

TEST(DownloadTargetTest, AuthorizedUriStagesSequentiallyThenHostPublishes) {
    TempRoot tmp("uri");
    auto authority = std::make_shared<MockHostAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::AuthorizedUri;
    target.uri = "content://com.example.documents/download/42";
    target.authorization_token = "uri-token";
    target.expected_size = 8;

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    EXPECT_EQ(creation.mode, TargetWriteMode::Sequential);
    creation.sink->write_at(0, "abcd", 4);
    creation.sink->write_at(4, "efgh", 4);
    EXPECT_TRUE(creation.sink->publish().ok);
    EXPECT_EQ(authority->publish_calls, 1);
    EXPECT_EQ(authority->published_bytes, "abcdefgh");
    EXPECT_EQ(authority->last_target.uri, target.uri);
    EXPECT_FALSE(std::filesystem::exists(authority->last_staged_path));
}

TEST(DownloadTargetTest, FileDescriptorUsesPrivateStagingWithoutDirectWrite) {
    TempRoot tmp("fd");
    auto authority = std::make_shared<MockHostAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::FileDescriptor;
    target.file_descriptor = 17;
    target.authorization_token = "fd-token";
    target.expected_size = 5;

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    EXPECT_EQ(creation.mode, TargetWriteMode::Sequential);
    creation.sink->write_at(0, "hello", 5);
    EXPECT_TRUE(creation.sink->publish().ok);
    EXPECT_EQ(authority->last_target.file_descriptor, 17);
    EXPECT_EQ(authority->published_bytes, "hello");
}

TEST(DownloadTargetTest, NonSeekableRejectsOutOfOrderWriteWithoutFalseCompletion) {
    TempRoot tmp("nonseek");
    auto authority = std::make_shared<MockHostAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::AuthorizedUri;
    target.uri = "content://example/1";
    target.authorization_token = "uri-token";
    target.expected_size = 16;

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    creation.sink->write_at(0, "abcd", 4);
    EXPECT_THROW(creation.sink->write_at(8, "efgh", 4), std::runtime_error);
    const auto published = creation.sink->publish();
    EXPECT_FALSE(published.ok);
    EXPECT_EQ(published.reason_code, "incomplete_bytes");
    EXPECT_FALSE(creation.sink->is_published());
    EXPECT_EQ(authority->publish_calls, 0);
    creation.sink->abort();
    EXPECT_TRUE(creation.sink->is_aborted());
    EXPECT_FALSE(std::filesystem::exists(authority->staging_path(target, tmp.path / "private")));
}

TEST(DownloadTargetTest, AuthorizationRevocationBlocksWriteAndPublish) {
    TempRoot tmp("revoke");
    auto authority = std::make_shared<MockHostAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::AuthorizedUri;
    target.uri = "content://example/2";
    target.authorization_token = "uri-token";

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    creation.sink->write_at(0, "abcd", 4);
    authority->authorized = false;
    try {
        creation.sink->write_at(4, "efgh", 4);
        FAIL() << "expected authorization_revoked";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("authorization_revoked"),
                  std::string::npos);
    }
    const auto published = creation.sink->publish();
    EXPECT_FALSE(published.ok);
    EXPECT_EQ(published.reason_code, "authorization_revoked");
    EXPECT_EQ(authority->publish_calls, 0);
    creation.sink->abort();
    EXPECT_FALSE(std::filesystem::exists(authority->staging_path(target, tmp.path / "private")));
}

TEST(DownloadTargetTest, InsufficientSpaceIsReportedWithoutPublishing) {
    TempRoot tmp("space");
    auto authority = std::make_shared<MockHostAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::AuthorizedUri;
    target.uri = "content://example/3";
    target.authorization_token = "uri-token";

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    const auto available = std::filesystem::space(tmp.path / "private").available;
    try {
        creation.sink->write_at(0, "x", static_cast<std::size_t>(available + 1));
        FAIL() << "expected insufficient_space";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("insufficient_space"),
                  std::string::npos);
    }
    EXPECT_FALSE(creation.sink->publish().ok);
    EXPECT_EQ(authority->publish_calls, 0);
    EXPECT_EQ(creation.sink->written_bytes(), 0u);
}

TEST(DownloadTargetTest, InterruptedPublishKeepsStagingAndAllowsRetry) {
    TempRoot tmp("interrupt");
    auto authority = std::make_shared<MockHostAuthority>();
    authority->fail_first_publish = true;
    DownloadTarget target;
    target.kind = DownloadTargetKind::AuthorizedUri;
    target.uri = "content://example/4";
    target.authorization_token = "uri-token";
    target.expected_size = 4;

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    creation.sink->write_at(0, "data", 4);
    const auto first = creation.sink->publish();
    EXPECT_FALSE(first.ok);
    EXPECT_EQ(first.reason_code, "publish_interrupted");
    EXPECT_FALSE(creation.sink->is_published());
    EXPECT_TRUE(std::filesystem::exists(authority->last_staged_path));
    EXPECT_EQ(authority->published_bytes, "");

    const auto second = creation.sink->publish();
    EXPECT_TRUE(second.ok);
    EXPECT_EQ(authority->published_bytes, "data");
    EXPECT_FALSE(std::filesystem::exists(authority->last_staged_path));
}

TEST(DownloadTargetTest, AbortPreservesExistingTargetAndMissingAuthorityDenies) {
    TempRoot tmp("abort");
    const std::filesystem::path final_path = tmp.path / "existing.bin";
    {
        std::ofstream out(final_path, std::ios::binary);
        out << "sentinel";
    }
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = final_path;
    auto authority = std::make_shared<DefaultTargetAuthority>();

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    creation.sink->write_at(0, "new", 3);
    const auto published = creation.sink->publish();
    EXPECT_FALSE(published.ok);
    EXPECT_EQ(published.reason_code, "target_exists");
    EXPECT_EQ(read_file(final_path), "sentinel");
    creation.sink->abort();
    EXPECT_EQ(read_file(final_path), "sentinel");

    EXPECT_EQ(make_download_target_sink(target, nullptr, tmp.path / "private")
                  .reason_code,
              "missing_authority");
    DownloadTarget uri_target;
    uri_target.kind = DownloadTargetKind::AuthorizedUri;
    uri_target.uri = "content://example/5";
    EXPECT_EQ(make_download_target_sink(uri_target, authority, tmp.path / "private")
                  .reason_code,
              "host_authority_required");
}

} // namespace
} // namespace falcon
