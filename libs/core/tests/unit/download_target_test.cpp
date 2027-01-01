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
#include <limits>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <process.h>
#define FALCON_MOB004_TEST_PID _getpid()
#else
#include <unistd.h>
#define FALCON_MOB004_TEST_PID getpid()
#endif

namespace falcon {
namespace {

struct TempRoot {
    std::filesystem::path path;
    // CTest runs each gtest_discover_tests entry in its own process. Include
    // the process id so parallel processes cannot share and delete the same
    // staging directory.
    explicit TempRoot(const std::string& name)
        : path(std::filesystem::temp_directory_path() /
               ("mob004-" + name + "-" +
                std::to_string(static_cast<unsigned long long>(
                    FALCON_MOB004_TEST_PID)) +
                "-" +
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

void write_file(const std::filesystem::path& path, const std::string& content) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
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
    // Use a size larger than any possible free space instead of sampling
    // filesystem::space() first: free space can grow between the test sample
    // and the sink's own check, which would let the write proceed with a
    // 1-byte source buffer and crash on macOS CI.
    constexpr auto kImpossibleSize = std::numeric_limits<std::size_t>::max();
    try {
        creation.sink->write_at(0, "x", kImpossibleSize);
        FAIL() << "expected insufficient_space";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("insufficient_space"),
                  std::string::npos);
    }
    EXPECT_FALSE(creation.sink->publish().ok);
    EXPECT_EQ(authority->publish_calls, 0);
    EXPECT_EQ(creation.sink->written_bytes(), 0u);
}

TEST(DownloadTargetTest, InsufficientSpaceDoesNotReadCallerBuffer) {
    TempRoot tmp("null-buffer");
    auto authority = std::make_shared<MockHostAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::AuthorizedUri;
    target.uri = "content://example/null-buffer";
    target.authorization_token = "uri-token";

    auto creation = make_download_target_sink(target, authority, tmp.path / "private");
    ASSERT_NE(creation.sink, nullptr);
    try {
        creation.sink->write_at(0, nullptr,
                                std::numeric_limits<std::size_t>::max());
        FAIL() << "expected insufficient_space";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("insufficient_space"),
                  std::string::npos);
    }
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

class ConfigurableAuthority final : public ITargetAuthority {
public:
    TargetCapabilities caps{true, true, true};
    bool allow_authorize = true;
    bool empty_staged = false;
    std::filesystem::path staged;
    [[nodiscard]] bool authorize(const DownloadTarget&, std::string& reason) const override {
        if (!allow_authorize) { reason = "denied_by_policy"; return false; }
        return true;
    }
    [[nodiscard]] TargetCapabilities capabilities(const DownloadTarget&) const override {
        return caps;
    }
    [[nodiscard]] std::filesystem::path staging_path(
        const DownloadTarget&, const std::filesystem::path& root) const override {
        if (empty_staged) return {};
        return staged.empty() ? root / "custom.part" : staged;
    }
    DownloadPublishResult publish(const std::filesystem::path&,
                                  const DownloadTarget&) override {
        return {true, "published", ""};
    }
};

TEST(DownloadTargetTest, KindNamesIdentityAndDefaultAuthorityRejections) {
    EXPECT_STREQ(download_target_kind_name(DownloadTargetKind::FilePath), "file_path");
    EXPECT_STREQ(download_target_kind_name(DownloadTargetKind::AuthorizedUri), "authorized_uri");
    EXPECT_STREQ(download_target_kind_name(DownloadTargetKind::FileDescriptor), "file_descriptor");
    EXPECT_STREQ(download_target_kind_name(static_cast<DownloadTargetKind>(255)), "unknown");

    DefaultTargetAuthority authority;
    std::string reason;
    DownloadTarget empty_path;
    empty_path.kind = DownloadTargetKind::FilePath;
    EXPECT_FALSE(authority.authorize(empty_path, reason));
    EXPECT_EQ(reason, "empty_target_path");
    DownloadTarget unknown_target;
    unknown_target.kind = static_cast<DownloadTargetKind>(255);
    EXPECT_FALSE(authority.authorize(unknown_target, reason));
    EXPECT_EQ(reason, "unknown_target_kind");
    const auto unknown_caps = authority.capabilities(unknown_target);
    EXPECT_FALSE(unknown_caps.random_write);
    EXPECT_FALSE(unknown_caps.seekable);
    EXPECT_TRUE(unknown_caps.stage_and_publish);

    DownloadTarget uri_target;
    uri_target.kind = DownloadTargetKind::AuthorizedUri;
    uri_target.uri = "content://downloads/1";
    uri_target.authorization_token = "token-a";
    EXPECT_FALSE(authority.authorize(uri_target, reason));
    EXPECT_EQ(reason, "host_authority_required");
    const auto uri_stage = authority.staging_path(uri_target, "/tmp/stage");
    EXPECT_NE(uri_stage.filename().string().find(".part"), std::string::npos);

    DownloadTarget fd_target;
    fd_target.kind = DownloadTargetKind::FileDescriptor;
    fd_target.file_descriptor = 42;
    fd_target.authorization_token = "token-b";
    EXPECT_FALSE(authority.authorize(fd_target, reason));
    EXPECT_EQ(reason, "host_authority_required");
    EXPECT_NE(authority.staging_path(fd_target, "/tmp/stage"), uri_stage);
    EXPECT_FALSE(authority.publish("/tmp/stage/f.part", uri_target).ok);
    EXPECT_EQ(authority.publish("/tmp/stage/f.part", uri_target).reason_code,
              "host_authority_required");
}

TEST(DownloadTargetTest, FactoryRejectsInvalidAuthorityCapabilitiesAndStagingRoot) {
    TempRoot tmp("factory-errors");
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = tmp.path / "final.bin";

    EXPECT_EQ(make_download_target_sink(target, nullptr, tmp.path / "stage").reason_code,
              "missing_authority");

    auto authority = std::make_shared<ConfigurableAuthority>();
    authority->allow_authorize = false;
    EXPECT_EQ(make_download_target_sink(target, authority, tmp.path / "stage").reason_code,
              "denied_by_policy");
    authority->allow_authorize = true;

    authority->caps = {false, false, false};
    EXPECT_EQ(make_download_target_sink(target, authority, tmp.path / "stage").reason_code,
              "staging_unsupported");
    authority->caps = {true, false, true};
    EXPECT_EQ(make_download_target_sink(target, authority, tmp.path / "stage").reason_code,
              "inconsistent_capabilities");
    authority->caps = {true, true, true};

    const std::filesystem::path blocked_root = tmp.path / "file-not-dir";
    { std::ofstream out(blocked_root); out << "x"; }
    EXPECT_EQ(make_download_target_sink(target, authority, blocked_root / "stage").reason_code,
              "staging_dir_failed");
    authority->staged = "";
    const auto valid = make_download_target_sink(target, authority, tmp.path / "stage");
    EXPECT_NE(valid.sink, nullptr);
    EXPECT_TRUE(valid.reason_code.empty());
}

TEST(DownloadTargetTest, WriteBoundsAndClosedSinkAreEnforced) {
    TempRoot tmp("write-bounds");
    auto authority = std::make_shared<DefaultTargetAuthority>();
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = tmp.path / "out.bin";
    target.expected_size = 4;
    const auto creation = make_download_target_sink(target, authority, tmp.path / "stage");
    ASSERT_NE(creation.sink, nullptr) << creation.reason_code;

    EXPECT_THROW(creation.sink->write_at(UINT64_MAX - 2, "abc", 3),
                 std::runtime_error);
    EXPECT_THROW(creation.sink->write_at(2, "abc", 3), std::runtime_error);
    creation.sink->write_at(0, "ab", 2);

    creation.sink->abort();
    EXPECT_THROW(creation.sink->write_at(0, "x", 1), std::runtime_error);
    EXPECT_THROW(creation.sink->flush_durable(), std::runtime_error);
    EXPECT_EQ(creation.sink->publish().reason_code, "sink_aborted");

    target.expected_size = 2;
    const auto staged = authority->staging_path(target, tmp.path / "stage");
    const auto second = make_download_target_sink(target, authority, tmp.path / "stage");
    ASSERT_NE(second.sink, nullptr) << second.reason_code;
    second.sink->write_at(0, "ab", 2);
    std::filesystem::permissions(staged, std::filesystem::perms::owner_read,
                                 std::filesystem::perm_options::replace);
    EXPECT_EQ(second.sink->publish().reason_code, "flush_failed");
    std::filesystem::permissions(staged,
                                 std::filesystem::perms::owner_read |
                                     std::filesystem::perms::owner_write,
                                 std::filesystem::perm_options::replace);
}

TEST(DownloadTargetTest, DefaultAuthorityReplacesExistingTargetViaCopyFallback) {
    TempRoot tmp("replace-fallback");
    const auto staged = tmp.path / "staged.bin";
    const auto final_path = tmp.path / "final.bin";
    write_file(staged, "new content");
    write_file(final_path, "old content");

    DefaultTargetAuthority authority;
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = final_path;
    target.allow_replace = true;
    const auto result = authority.publish(staged, target);
    EXPECT_TRUE(result.ok) << result.reason_code;
    EXPECT_EQ(read_file(final_path), "new content");
    EXPECT_FALSE(std::filesystem::exists(staged));
}

TEST(DownloadTargetTest, EmptyStagingPathIsRejected) {
    TempRoot tmp("empty-staging");
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = tmp.path / "final.bin";
    auto authority = std::make_shared<ConfigurableAuthority>();
    authority->empty_staged = true;
    const auto creation = make_download_target_sink(target, authority, tmp.path / "stage");
    EXPECT_EQ(creation.reason_code, "invalid_staging_path");
    EXPECT_EQ(creation.sink, nullptr);
}

TEST(DownloadTargetTest, DefaultAuthorityStagingPathCoversUnknownTargetKind) {
    DefaultTargetAuthority authority;
    DownloadTarget target;
    target.kind = static_cast<DownloadTargetKind>(255);
    std::string reason;
    EXPECT_FALSE(authority.authorize(target, reason));
    EXPECT_EQ(reason, "unknown_target_kind");
    const auto staged = authority.staging_path(target, "/tmp/stage");
    EXPECT_EQ(staged.parent_path(), std::filesystem::path("/tmp/stage"));
    EXPECT_EQ(staged.extension(), ".part");
    EXPECT_NE(staged.filename().string().find("falcon-stage-"), std::string::npos);
}

TEST(DownloadTargetTest, StagingParentUnderRegularFileIsRejected) {
    TempRoot tmp("staging-parent-file");
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = tmp.path / "final.bin";

    const auto blocker = tmp.path / "blocker";
    write_file(blocker, "not a directory");

    auto authority = std::make_shared<ConfigurableAuthority>();
    authority->staged = blocker / "nested" / "custom.part";
    const auto creation = make_download_target_sink(target, authority, tmp.path / "stage");
    EXPECT_EQ(creation.reason_code, "staging_dir_failed");
    EXPECT_EQ(creation.sink, nullptr);
}

TEST(DownloadTargetTest, SequentialSinkReportsWriteAndFlushFailures) {
    TempRoot tmp("sequential-failures");
    DownloadTarget target;
    target.kind = DownloadTargetKind::FilePath;
    target.path = tmp.path / "final.bin";

    const auto staged = tmp.path / "stage" / "custom.part";
    std::filesystem::create_directories(staged);
    write_file(staged / "blocker", "keep directory non-empty");

    auto authority = std::make_shared<ConfigurableAuthority>();
    authority->caps = {false, true, true};
    authority->staged = staged;
    const auto creation = make_download_target_sink(target, authority, tmp.path / "stage");
    ASSERT_NE(creation.sink, nullptr) << creation.reason_code;
    EXPECT_THROW(creation.sink->write_at(0, "ab", 2), std::runtime_error);
    EXPECT_THROW(creation.sink->flush_durable(), std::runtime_error);
}

} // namespace
} // namespace falcon
