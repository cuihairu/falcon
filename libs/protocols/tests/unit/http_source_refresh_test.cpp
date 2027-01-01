// Tests for HttpHandler::validate_replacement: signed URL renewal, checkpoint
// binding, redirect/HEAD probe policy and identity safety boundaries.

#include "http_handler_edges_test_common.hpp"

#include <falcon/file_hash.hpp>

#include <iomanip>
#include <sstream>
#include <string>

namespace {

std::string digest_hex() {
    return std::string(64, 'a');
}

std::string url_scope(const std::string& url) {
    return FileHasher::calculate(url.data(), url.size(), HashAlgorithm::SHA256);
}

void write_segmented_checkpoint(const std::string& temp, const std::string& url,
                                std::uint64_t size, const std::string& version,
                                const std::string& manifest_key) {
    std::ofstream sidecar(temp + ".version", std::ios::binary | std::ios::trunc);
    sidecar << size << ' ' << std::quoted(url_scope(url)) << ' '
            << std::quoted(version) << '\n';
    sidecar.close();
    fs::create_directories(temp + ".parts");
    const auto base = (fs::path(temp + ".parts") / "data.falcon.tmp").string();
    std::ofstream manifest(base + ".segver", std::ios::binary | std::ios::trunc);
    manifest << "Falcon-Ranges-1\n" << manifest_key << '\n';
}

class HttpSourceRefreshTest : public HttpHandlerEdgesTest {
protected:
    std::string previous_url() { return server().url("/file.bin?token=old"); }
    std::string replacement_url() { return server().url("/file.bin?token=new"); }
    std::string output_path() { return dir_.file("file.bin"); }
    std::string temp_path() { return output_path() + ".falcon.tmp"; }

    void set_file_response(const std::string& body, const std::string& etag,
                           bool support_range = true) {
        FakeResponse resp;
        resp.body = body;
        resp.support_range = support_range;
        resp.headers = {{"Accept-Ranges", "bytes"}, {"ETag", etag}};
        server().set_response("/file.bin", resp);
    }

    TempDir dir_;
};

TEST_F(HttpSourceRefreshTest, InvalidUrlIsRejectedBeforeAnyProbe) {
    DownloadOptions options;
    EXPECT_EQ(handler()->validate_replacement(previous_url(), "ftp://host.invalid/x",
                                              output_path(), options, "", "").status,
              RefreshStatus::InvalidUrl);
    EXPECT_EQ(handler()->validate_replacement(previous_url(),
                                              "http://user:pass@host.invalid/x",
                                              output_path(), options, "", "").status,
              RefreshStatus::InvalidUrl);
    EXPECT_EQ(handler()->validate_replacement(previous_url(),
                                              "http://host.invalid/a\\b",
                                              output_path(), options, "", "").status,
              RefreshStatus::InvalidUrl);
}

TEST_F(HttpSourceRefreshTest, ConfirmedDigestMismatchIsContentChanged) {
    DownloadOptions options;
    options.expected_sha256 = digest_hex();
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options,
                                              std::string(64, 'b'), "").status,
              RefreshStatus::ContentChanged);
}

TEST_F(HttpSourceRefreshTest, DifferentBarePathWithoutDigestIsIdentityUnknown) {
    DownloadOptions options;
    EXPECT_EQ(handler()->validate_replacement(previous_url(),
                                              server().url("/other.bin?token=new"),
                                              output_path(), options, "", "").status,
              RefreshStatus::IdentityUnknown);
}

TEST_F(HttpSourceRefreshTest, MissingCheckpointIsRejected) {
    set_file_response("0123456789", "\"v1\"");
    DownloadOptions options;
    options.max_connections = 1;
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::NoCheckpoint);
}

TEST_F(HttpSourceRefreshTest, StreamCheckpointValidatesSignedQueryRenewal) {
    set_file_response("0123456789", "\"v1\"");
    writeFile(temp_path(), "01234");
    writeStreamCheckpoint(temp_path(), previous_url(), 5, 10, "\"v1\"");

    DownloadOptions options;
    options.max_connections = 1;
    options.resume_enabled = true;
    const auto plan = handler()->validate_replacement(
        previous_url(), replacement_url(), output_path(), options, "", "");
    EXPECT_EQ(plan.status, RefreshStatus::Validated);
    EXPECT_TRUE(plan.stream);
    EXPECT_EQ(plan.info.total_size, 10u);
    EXPECT_EQ(plan.info.etag, "\"v1\"");
    EXPECT_EQ(plan.info.resume_scope, url_scope(previous_url()));

    // The renewed session must resume the saved prefix using the new URL.
    auto params = streamParameters("renewed", 1, replacement_url(), output_path(), options);
    params.file_info = plan.info;
    params.file_info.url = replacement_url();
    runHttpSession(*handler(), params);
    EXPECT_EQ(readFile(output_path()), "0123456789");
    const auto requests = server().requests();
    const auto get = std::find_if(requests.begin(), requests.end(),
                                  [](const RecordedRequest& r) { return r.method == "GET"; });
    ASSERT_NE(get, requests.end());
    EXPECT_EQ(get->range, "bytes=5-9");
    EXPECT_EQ(get->headers.count("authorization"), 0u);
}

TEST_F(HttpSourceRefreshTest, UnrelatedCheckpointScopeIsRejected) {
    set_file_response("0123456789", "\"v1\"");
    writeFile(temp_path(), "01234");
    writeStreamCheckpoint(temp_path(), "http://other.invalid/file", 5, 10, "\"v1\"");

    DownloadOptions options;
    options.max_connections = 1;
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::NoCheckpoint);
}

TEST_F(HttpSourceRefreshTest, ProbeDoesNotFollowRedirectsAndRejectsHttpErrors) {
    writeFile(temp_path(), "01234");
    writeStreamCheckpoint(temp_path(), previous_url(), 5, 10, "\"v1\"");
    DownloadOptions options;
    options.max_connections = 1;

    FakeResponse redirect;
    redirect.status = 302;
    redirect.status_text = "Found";
    redirect.headers = {{"Location", "/file.bin"}};
    server().set_response("/file.bin", redirect);
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::ProbeFailed);

    FakeResponse missing;
    missing.status = 404;
    missing.status_text = "Not Found";
    server().set_response("/file.bin", missing);
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::ProbeFailed);
}

TEST_F(HttpSourceRefreshTest, MissingAcceptRangesIsRangeUnavailable) {
    FakeResponse resp;
    resp.body = "0123456789";
    resp.headers = {{"ETag", "\"v1\""}};
    server().set_response("/file.bin", resp);
    writeFile(temp_path(), "01234");
    writeStreamCheckpoint(temp_path(), previous_url(), 5, 10, "\"v1\"");

    DownloadOptions options;
    options.max_connections = 1;
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::RangeUnavailable);
}

TEST_F(HttpSourceRefreshTest, SizeAndEtagChangesAreContentChanged) {
    writeFile(temp_path(), "01234");
    DownloadOptions options;
    options.max_connections = 1;

    set_file_response("012345678901", "\"v1\"");
    writeStreamCheckpoint(temp_path(), previous_url(), 5, 10, "\"v1\"");
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::ContentChanged);

    set_file_response("0123456789", "\"v2\"");
    writeStreamCheckpoint(temp_path(), previous_url(), 5, 10, "\"v1\"");
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::ContentChanged);

    set_file_response("0123456789", "W/\"v1\"");
    writeStreamCheckpoint(temp_path(), previous_url(), 5, 10, "\"v1\"");
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::IdentityUnknown);
}

TEST_F(HttpSourceRefreshTest, SegmentedCheckpointValidatesDigestRenewal) {
    set_file_response("0123456789", "\"v1\"");
    const auto expected = digest_hex();
    const auto version = "sha256:" + expected;
    write_segmented_checkpoint(temp_path(), previous_url(), 10, version,
                               url_scope(previous_url()) + ":" + version);

    DownloadOptions options;
    options.max_connections = 4;
    options.expected_sha256 = expected;
    const auto plan = handler()->validate_replacement(
        previous_url(), replacement_url(), output_path(), options, expected, "");
    EXPECT_EQ(plan.status, RefreshStatus::Validated);
    EXPECT_FALSE(plan.stream);
    EXPECT_EQ(plan.info.total_size, 10u);
    EXPECT_EQ(plan.info.expected_sha256, expected);
    EXPECT_EQ(plan.info.resume_scope, url_scope(previous_url()));
}

TEST_F(HttpSourceRefreshTest, SegmentedCheckpointValidatesEtagAndRejectsBadManifest) {
    set_file_response("0123456789", "\"v1\"");
    const auto version = "etag:\"v1\"";
    DownloadOptions options;
    options.max_connections = 4;

    write_segmented_checkpoint(temp_path(), previous_url(), 10, version,
                               url_scope(previous_url()) + ":" + version);
    const auto plan = handler()->validate_replacement(
        previous_url(), replacement_url(), output_path(), options, "", "");
    EXPECT_EQ(plan.status, RefreshStatus::Validated);
    EXPECT_FALSE(plan.stream);
    EXPECT_EQ(plan.info.resume_scope, url_scope(previous_url()));

    write_segmented_checkpoint(temp_path(), previous_url(), 10, version,
                               url_scope(previous_url()) + ":wrong-key");
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::NoCheckpoint);
}

TEST_F(HttpSourceRefreshTest, SegmentedCheckpointWithoutDigestRequiresStrongVersion) {
    set_file_response("0123456789", "\"v1\"");
    DownloadOptions options;
    options.max_connections = 4;
    write_segmented_checkpoint(temp_path(), previous_url(), 10, "weak-version",
                               url_scope(previous_url()) + ":weak-version");
    EXPECT_EQ(handler()->validate_replacement(previous_url(), replacement_url(),
                                              output_path(), options, "", "").status,
              RefreshStatus::IdentityUnknown);
}

}  // namespace
