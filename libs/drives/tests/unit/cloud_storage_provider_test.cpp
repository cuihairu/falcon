/**
 * @file cloud_storage_provider_test.cpp
 * @brief CLOUD-PLUGIN-ALL-001 mock API regression for pCloud / Nextcloud
 *
 * pCloud REST adapter is verified against a mock host service table: the
 * host http_get/http_post return canned JSON and record requests, so the
 * authenticate / quota / getfilelink flow is asserted without real network
 * or provider credentials. Nextcloud public-share transformation is pure
 * string logic verified through the same manager path.
 */

#include <gtest/gtest.h>

#include <falcon/drives/cloud_storage_plugin.hpp>
#include <falcon/drives/plugin_loader.hpp>

#include <algorithm>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace {

struct MockRequest {
    std::string method;
    std::string url;
    std::vector<std::pair<std::string, std::string>> headers;
};

/// Host service table stub: canned JSON responses keyed by URL substring.
class MockHostApi {
public:
    void add_response(const std::string& url_contains, std::string body) {
        responses_.emplace_back(url_contains, std::move(body));
    }

    const std::vector<MockRequest>& requests() const { return requests_; }

    void clear_requests() { requests_.clear(); }

    falcon_host_api* api() {
        api_.abi_version = FALCON_PLUGIN_ABI_VERSION;
        api_.host_data = this;
        api_.allocate = &MockHostApi::allocate_impl;
        api_.deallocate = &MockHostApi::deallocate_impl;
        api_.http_get = &MockHostApi::http_get_impl;
        api_.http_post = &MockHostApi::http_post_impl;
        api_.log = nullptr;
        api_.extension = nullptr;
        return &api_;
    }

private:
    static MockHostApi* self(void* host_data) {
        return static_cast<MockHostApi*>(host_data);
    }

    static void* FALCON_CALL allocate_impl(void*, size_t bytes) {
        return new char[bytes];
    }

    static void FALCON_CALL deallocate_impl(void*, void* ptr) {
        delete[] static_cast<char*>(ptr);
    }

    static std::string view_to_string(falcon_str view) {
        if (!view.data || view.size == 0) return {};
        return std::string(view.data, view.size);
    }

    void record(const char* method, falcon_str url,
                const falcon_http_header* headers, uint32_t header_count) {
        MockRequest req;
        req.method = method;
        req.url = view_to_string(url);
        for (uint32_t i = 0; i < header_count; ++i) {
            req.headers.emplace_back(view_to_string(headers[i].name),
                                     view_to_string(headers[i].value));
        }
        requests_.push_back(std::move(req));
    }

    std::string body_for(const std::string& url) {
        for (const auto& entry : responses_) {
            if (url.find(entry.first) != std::string::npos) return entry.second;
        }
        return {};
    }

    void answer(falcon_str url, const falcon_http_header* headers,
                uint32_t header_count, const char* method,
                falcon_http_response* out) {
        record(method, url, headers, header_count);
        const std::string body = body_for(view_to_string(url));
        // The plugin copies the body then frees it through deallocate, so
        // hand out a fresh allocation that matches deallocate_impl.
        char* copy = nullptr;
        if (!body.empty()) {
            copy = new char[body.size()];
            std::memcpy(copy, body.data(), body.size());
        }
        out->body = falcon_str{copy, static_cast<uint32_t>(body.size())};
        out->status_code = 200;
        out->error = falcon_str{nullptr, 0};
    }

    static void FALCON_CALL http_get_impl(void* host_data, falcon_str url,
                                          const falcon_http_header* headers,
                                          uint32_t header_count, int32_t,
                                          falcon_http_response* out) {
        self(host_data)->answer(url, headers, header_count, "GET", out);
    }

    static void FALCON_CALL http_post_impl(void* host_data, falcon_str url,
                                           falcon_str body,
                                           const falcon_http_header* headers,
                                           uint32_t header_count, int32_t,
                                           falcon_http_response* out) {
        (void)body;
        self(host_data)->answer(url, headers, header_count, "POST", out);
    }

    falcon_host_api api_{};
    std::vector<std::pair<std::string, std::string>> responses_;
    std::vector<MockRequest> requests_;
};

/// Fixture: swap the loader host API for the mock, build a manager (which
/// instantiates the default plugin set through the loaded DLL), restore the
/// previous host on teardown.
class CloudProviderMockTest : public ::testing::Test {
protected:
    void SetUp() override {
        previous_host_ = falcon::drives::PluginLoader::host_api();

        // Plugin instances capture the host table through
        // falcon::set_cloud_host_api at creation time. Plugins are created
        // by index and never unloaded, so once this case swaps the host
        // table every later CloudStorageManager sees the same mock. The
        // teardown must restore the plugin's internal slot by constructing
        // a throwaway manager with the real host table again.
        falcon::drives::PluginLoader::set_host_api(host_.api());
        manager_ = std::make_unique<falcon::CloudStorageManager>();

        for (auto* plugin : manager_->plugins()) {
            if (plugin->platform_type() == falcon::CloudPlatform::Pcloud) pcloud_ = plugin;
            if (plugin->platform_type() == falcon::CloudPlatform::Nextcloud) nextcloud_ = plugin;
        }
        if (!pcloud_ || !nextcloud_) {
            manager_.reset();
            GTEST_SKIP() << "cloud_storage plugin DLL not loadable from test dir";
        }
    }

    void TearDown() override {
        manager_.reset();
        falcon::drives::PluginLoader::set_host_api(previous_host_);
        // Re-inject the real host table into the plugin's captured slot.
        falcon::CloudStorageManager restored;
        (void)restored;
    }

    static bool saw_header(const MockRequest& req, const std::string& name,
                           const std::string& value_prefix) {
        return std::any_of(req.headers.begin(), req.headers.end(),
                           [&](const auto& kv) {
                               return kv.first == name &&
                                      kv.second.rfind(value_prefix, 0) == 0;
                           });
    }

    MockHostApi host_;
    const falcon_host_api* previous_host_ = nullptr;
    std::unique_ptr<falcon::CloudStorageManager> manager_;
    falcon::ICloudStoragePlugin* pcloud_ = nullptr;
    falcon::ICloudStoragePlugin* nextcloud_ = nullptr;
};

TEST_F(CloudProviderMockTest, PcloudAuthenticatesAndReadsQuotaViaMockApi) {
    host_.add_response("api.pcloud.com/userinfo",
                       R"({"result":0,"email":"user@example.test","userid":424242,)"
                       R"("usedquota":1024,"quota":20480})");

    EXPECT_TRUE(pcloud_->authenticate("tok-abc"));

    const auto user = pcloud_->get_user_info();
    EXPECT_EQ(user.at("email"), "user@example.test");
    EXPECT_EQ(user.at("user_id"), "424242");

    const auto quota = pcloud_->get_quota_info();
    EXPECT_EQ(quota.at("used"), 1024u);
    EXPECT_EQ(quota.at("total"), 20480u);

    ASSERT_FALSE(host_.requests().empty());
    const MockRequest& req = host_.requests().back();
    EXPECT_EQ(req.method, "GET");
    EXPECT_NE(req.url.find("api.pcloud.com/userinfo"), std::string::npos);
    EXPECT_TRUE(saw_header(req, "Authorization", "Bearer tok-abc"));
}

TEST_F(CloudProviderMockTest, PcloudRejectsEmptyTokenWithoutRequest) {
    EXPECT_FALSE(pcloud_->authenticate(""));
    EXPECT_TRUE(host_.requests().empty());
}

TEST_F(CloudProviderMockTest, PcloudRejectsErrorResultFromApi) {
    host_.add_response("api.pcloud.com/userinfo", R"({"result":1,"error":"bad auth"})");
    EXPECT_FALSE(pcloud_->authenticate("tok-bad"));
}

TEST_F(CloudProviderMockTest, PcloudDownloadUrlAssembledFromGetfilelink) {
    host_.add_response("api.pcloud.com/userinfo",
                       R"({"result":0,"email":"user@example.test","userid":7,)"
                       R"("usedquota":1,"quota":10})");
    host_.add_response("api.pcloud.com/getfilelink",
                       R"({"result":0,"hosts":["api.pcloud.com"],"path":"/dl/file-77"})");

    ASSERT_TRUE(pcloud_->authenticate("tok-77"));
    host_.clear_requests();

    const std::string url = pcloud_->get_download_url("77");
    EXPECT_EQ(url, "https://api.pcloud.com/dl/file-77");

    ASSERT_FALSE(host_.requests().empty());
    const MockRequest& req = host_.requests().back();
    EXPECT_NE(req.url.find("api.pcloud.com/getfilelink"), std::string::npos);
    EXPECT_NE(req.url.find("fileid=77"), std::string::npos);
    EXPECT_TRUE(saw_header(req, "Authorization", "Bearer tok-77"));
}

TEST_F(CloudProviderMockTest, PcloudDownloadUrlWithoutTokenIsEmpty) {
    host_.clear_requests();
    EXPECT_EQ(pcloud_->get_download_url("55"), std::string());
}

TEST_F(CloudProviderMockTest, NextcloudShareLinkAppendsDownloadSuffix) {
    host_.add_response("cloud.example.test",
                       "<html><head><title>Report 2026 - Nextcloud</title></head></html>");

    auto result = manager_->handle_share_link("https://cloud.example.test/s/AbCdEf01");
    EXPECT_TRUE(result.recognized);
    EXPECT_TRUE(result.success);
    EXPECT_EQ(result.platform_type, falcon::CloudPlatform::Nextcloud);
    ASSERT_EQ(result.files.size(), 1u);
    EXPECT_EQ(result.files[0].download_url,
              "https://cloud.example.test/s/AbCdEf01/download");
    EXPECT_EQ(result.files[0].name, "Report 2026");
}

TEST_F(CloudProviderMockTest, NextcloudShareLinkKeepsExistingDownloadSuffix) {
    host_.add_response("cloud.example.test", "<title>Doc - Nextcloud</title>");

    auto result = manager_->handle_share_link(
        "https://cloud.example.test/s/AbCdEf01/download");
    EXPECT_TRUE(result.success);
    ASSERT_EQ(result.files.size(), 1u);
    EXPECT_EQ(result.files[0].download_url,
              "https://cloud.example.test/s/AbCdEf01/download");
}

TEST_F(CloudProviderMockTest, DetectPlatformCoversPcloudAndNextcloud) {
    EXPECT_EQ(falcon::CloudPlatform::Pcloud,
              falcon::CloudLinkDetector::detect_platform("https://u.pc.cd/Ab1Cd2"));
    EXPECT_EQ(falcon::CloudPlatform::Pcloud,
              falcon::CloudLinkDetector::detect_platform(
                  "https://my.pcloud.com/publink/show?code=kZAb12"));
    EXPECT_EQ(falcon::CloudPlatform::Nextcloud,
              falcon::CloudLinkDetector::detect_platform(
                  "https://cloud.example.test/s/AbCdEf01"));
    EXPECT_EQ(falcon::CloudPlatform::Nextcloud,
              falcon::CloudLinkDetector::detect_platform(
                  "https://cloud.example.test/s/AbCdEf01/download"));
}

TEST_F(CloudProviderMockTest, ExtractFileIdCoversPcloudAndNextcloud) {
    EXPECT_EQ("Ab1Cd2", falcon::CloudLinkDetector::extract_file_id(
                            "https://u.pc.cd/Ab1Cd2", falcon::CloudPlatform::Pcloud));
    EXPECT_EQ("AbCdEf01", falcon::CloudLinkDetector::extract_file_id(
                              "https://cloud.example.test/s/AbCdEf01",
                              falcon::CloudPlatform::Nextcloud));
}

} // namespace
