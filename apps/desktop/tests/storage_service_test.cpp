/**
 * @file storage_service_test.cpp
 * @brief StorageService unit tests (cloud storage bridge layer)
 *
 * Network red line: all success paths go through loopback MockHttpServer (shared
 * harness in libs/libfalcon-storage tests); failure paths use http://127.0.0.1:1
 * (loopback connection refused, fails in seconds, no external network) - same as the storage
 * package browser mock tests.
 *
 * Threading: list_directory callbacks are invoked directly on the QtConcurrent worker thread
 * (marshaled via QMutex); upload_file callbacks always return to the main thread via QueuedConnection;
 * signals emitted from worker threads are delivered queued via context-object connect,
 * and drained by spin_until (processEvents driven) - waitFor* on the same thread deadlocks
 * (same discipline as ipc_server_test).
 *
 * QSettings isolation: IniFormat UserScope redirected to a temp dir + clear() per test
 * so persistence round-trip cases never pollute real user settings.
 * @author Falcon Team
 * @date 2026-09-30
 */

#include "services/storage_service.hpp"
#include "services/detail/storage_connection_runner.hpp"
#include "mock_http_server.hpp"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QElapsedTimer>
#include <QFile>
#include <QMutex>
#include <QMutexLocker>
#include <QSettings>
#include <QTemporaryDir>
#include <QThread>

#include <functional>
#include <memory>
#include <atomic>
#include <chrono>

namespace {

using falcon::desktop::CloudStorageConfig;
using falcon::desktop::RemoteResourceInfo;
using falcon::desktop::StorageService;

// Spin on the event loop (same as ipc_server_test: waits must be processEvents driven)
bool spin_until(const std::function<bool()>& pred, int timeout_ms = 5000)
{
    QElapsedTimer timer;
    timer.start();
    while (!pred()) {
        if (timer.elapsed() >= timeout_ms) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 50);
        QThread::msleep(10);
    }
    return true;
}

CloudStorageConfig make_config(const QString& name, const QString& protocol,
                               const QString& bucket = QStringLiteral("testbucket"),
                               const QString& endpoint = QString())
{
    CloudStorageConfig config;
    config.name = name;
    config.protocol = protocol;
    config.endpoint = endpoint;
    config.access_key = QStringLiteral("AKIA_TEST");
    config.secret_key = QStringLiteral("secret");
    config.region = QStringLiteral("us-west-2");
    config.bucket = bucket;
    return config;
}

// Marshaled result of a worker-thread direct callback (list_directory family)
struct ListOutcome {
    QMutex mutex;
    bool invoked = false;
    QList<RemoteResourceInfo> resources;
};

class StorageServiceTest : public ::testing::Test
{
protected:
    void SetUp() override
    {
        QSettings settings; // Ini inside the isolated dir (see main)
        settings.clear();

        service = std::make_unique<StorageService>();
        // Fixture is not a QObject: qualify connect as QObject:: (static member lookup)
        QObject::connect(service.get(), &StorageService::connected, service.get(),
                [this](const QString& name) {
                    last_connected_name = name;
                    ++connected_count;
                });
        QObject::connect(service.get(), &StorageService::disconnected, service.get(),
                [this](const QString& name) {
                    last_disconnected_name = name;
                    ++disconnected_count;
                });
        QObject::connect(service.get(), &StorageService::error, service.get(),
                [this](const QString& name, const QString& message) {
                    last_error_name = name;
                    last_error_message = message;
                    ++error_count;
                });
        QObject::connect(service.get(), &StorageService::directory_loaded, service.get(),
                [this](const QString&, const QString& path,
                       const QList<RemoteResourceInfo>& resources) {
                    last_loaded_path = path;
                    last_loaded_resources = resources;
                    ++directory_loaded_count;
                });
        QObject::connect(service.get(), &StorageService::download_requested, service.get(),
                [this](const QString& url, const QString& local_path) {
                    last_download_url = url;
                    last_download_local = local_path;
                    ++download_requested_count;
                });
        QObject::connect(service.get(), &StorageService::connection_tested, service.get(),
                [this](const QString& name, const QString& status, const QString& message) {
                    last_tested_name = name;
                    last_tested_status = status;
                    last_tested_message = message;
                    ++connection_tested_count;
                });
    }

    std::unique_ptr<StorageService> service;

    // Signal observations (all delivered to the main thread queued/direct, drained by spin)
    int connected_count = 0;
    int disconnected_count = 0;
    int error_count = 0;
    int directory_loaded_count = 0;
    int download_requested_count = 0;
    QString last_connected_name;
    QString last_disconnected_name;
    QString last_error_name;
    QString last_error_message;
    QString last_loaded_path;
    QList<RemoteResourceInfo> last_loaded_resources;
    QString last_download_url;
    QString last_download_local;
    QString last_tested_name;
    QString last_tested_status;
    QString last_tested_message;
    int connection_tested_count = 0;
};

} // namespace

TEST(StorageConnectionRunnerTest, LateWorkerCompletionIsSafeAndDiscarded)
{
    auto completed = std::make_shared<std::atomic_bool>(false);
    const auto result = falcon::desktop::detail::run_connection_attempt(
        [completed]() {
            QThread::msleep(40);
            completed->store(true, std::memory_order_release);
            return true;
        }, std::chrono::milliseconds(1));

    ASSERT_FALSE(result.completed);
    ASSERT_FALSE(result.success);
    for (int i = 0; i < 100 && !completed->load(std::memory_order_acquire); ++i) {
        QThread::msleep(5);
    }
    EXPECT_TRUE(completed->load(std::memory_order_acquire));
}

// ---------- Configuration persistence ----------

TEST_F(StorageServiceTest, ConfigRoundTripAcrossInstances)
{
    const CloudStorageConfig a = make_config("primary", "s3", "media", "http://minio.local:9000");
    const CloudStorageConfig b = make_config("backup", "upyun", "files");
    service->save_config(a);
    service->save_config(b);

    // A fresh instance loads persisted configs (ctor load_configs)
    StorageService reloaded;
    const QList<CloudStorageConfig> configs = reloaded.load_configs();
    ASSERT_EQ(configs.size(), 2);

    const CloudStorageConfig* primary = nullptr;
    const CloudStorageConfig* backup = nullptr;
    for (const auto& c : configs) {
        if (c.name == "primary") {
            primary = &c;
        } else if (c.name == "backup") {
            backup = &c;
        }
    }
    ASSERT_NE(primary, nullptr);
    ASSERT_NE(backup, nullptr);
    // is_connected must not be falsely set by save (fresh save is always false)
    EXPECT_EQ(primary->protocol.toStdString(), "s3");
    EXPECT_EQ(primary->bucket.toStdString(), "media");
    EXPECT_EQ(primary->endpoint.toStdString(), "http://minio.local:9000");
    EXPECT_EQ(primary->access_key.toStdString(), "AKIA_TEST");
    EXPECT_EQ(primary->secret_key.toStdString(), "secret");
    EXPECT_EQ(primary->region.toStdString(), "us-west-2");
    EXPECT_FALSE(primary->is_connected);
    EXPECT_EQ(backup->protocol.toStdString(), "upyun");
    EXPECT_FALSE(backup->is_connected);
}

TEST_F(StorageServiceTest, SaveConfigUpdatesInPlaceByName)
{
    service->save_config(make_config("same", "s3", "old-bucket"));
    service->save_config(make_config("other", "oss", "kept"));
    // Saving the same name updates in place rather than appending
    service->save_config(make_config("same", "cos", "new-bucket"));

    const QList<CloudStorageConfig> configs = service->load_configs();
    ASSERT_EQ(configs.size(), 2);
    for (const auto& c : configs) {
        if (c.name == "same") {
            EXPECT_EQ(c.protocol.toStdString(), "cos");
            EXPECT_EQ(c.bucket.toStdString(), "new-bucket");
        } else {
            EXPECT_EQ(c.name.toStdString(), "other");
            EXPECT_EQ(c.bucket.toStdString(), "kept");
        }
    }
}

TEST_F(StorageServiceTest, RemoveConfigDeletesOnlyNamedEntry)
{
    service->save_config(make_config("a", "s3"));
    service->save_config(make_config("b", "oss"));

    service->remove_config("a");
    const QList<CloudStorageConfig> after = service->load_configs();
    ASSERT_EQ(after.size(), 1);
    EXPECT_EQ(after.first().name.toStdString(), "b");
}

// ---------- Connection management ----------

TEST_F(StorageServiceTest, FreshServiceHasNoConnections)
{
    EXPECT_TRUE(service->connected_storages().isEmpty());
    EXPECT_FALSE(service->is_connected("anything"));
}

TEST_F(StorageServiceTest, ConnectUnsupportedProtocolFailsWithError)
{
    // Unregistered protocol is absent from BrowserFactory: create_browser returns null
    // (webdav/dav/davs/webdavs are registered as WebDAV browsers, not unknown protocols)
    const bool ok = service->connect_storage(make_config("dav", "no-such-cloud"));
    EXPECT_FALSE(ok);
    EXPECT_FALSE(service->is_connected("dav"));
    EXPECT_TRUE(service->connected_storages().isEmpty());
    EXPECT_EQ(error_count, 1);
    EXPECT_EQ(last_error_name.toStdString(), "dav");
    EXPECT_TRUE(last_error_message.contains("Unsupported protocol",
                                            Qt::CaseInsensitive))
        << last_error_message.toStdString();
}

TEST_F(StorageServiceTest, ConnectUnreachableEndpointFailsCleanly)
{
    // Loopback port 1: refused instantly (no external network), full failure path
    const bool ok = service->connect_storage(
        make_config("dead", "s3", "bucket-x", "http://127.0.0.1:1"));
    EXPECT_FALSE(ok);
    EXPECT_FALSE(service->is_connected("dead"));
    EXPECT_TRUE(service->connected_storages().isEmpty());
    EXPECT_EQ(error_count, 1);
    EXPECT_EQ(last_error_name.toStdString(), "dead");
    EXPECT_FALSE(last_error_message.isEmpty());
}

TEST_F(StorageServiceTest, TestConnectionSftpUnreachableClassified)
{
#ifndef FALCON_ENABLE_STORAGE_SFTP
    GTEST_SKIP() << "SFTP browser is disabled in this build";
#endif
    // SFTP node probe (NAS-007): URL assembly (prepend sftp:// when endpoint lacks a scheme),
    // BrowserFactory creates a real SftpBrowser -> loopback refusal classified as
    // Unreachable. Loopback port 1 fails in seconds with no external network.
    CloudStorageConfig config;
    config.name = QStringLiteral("boxesftp");
    config.protocol = QStringLiteral("sftp");
    config.endpoint = QStringLiteral("127.0.0.1:1");
    config.access_key = QStringLiteral("user");
    config.secret_key = QStringLiteral("pass");

    service->test_connection(config);
    EXPECT_TRUE(spin_until([this] { return connection_tested_count == 1; }));
    EXPECT_EQ(last_tested_name.toStdString(), "boxesftp");
    EXPECT_EQ(last_tested_status.toStdString(), "unreachable");
}

TEST_F(StorageServiceTest, TestConnectionSmbUnreachableClassified)
{
#ifndef FALCON_ENABLE_STORAGE_SMB
    GTEST_SKIP() << "SMB browser is disabled in this build";
#endif
    // SMB node probe (NAS-006): URL assembly (endpoint with scheme passes through)
    // -> BrowserFactory creates a real SmbBrowser -> loopback refusal classified as Unreachable
    // Endpoint must include a share name (SMB semantics: missing share fails fast as
    // Failed, not Unreachable). Loopback port 1 fails in seconds with no external network.
    CloudStorageConfig config;
    config.name = QStringLiteral("boxsmb");
    config.protocol = QStringLiteral("smb");
    config.endpoint = QStringLiteral("smb://127.0.0.1:1/share");
    config.access_key = QStringLiteral("user");
    config.secret_key = QStringLiteral("pass");

    service->test_connection(config);
    EXPECT_TRUE(spin_until([this] { return connection_tested_count == 1; }));
    EXPECT_EQ(last_tested_name.toStdString(), "boxsmb");
    EXPECT_EQ(last_tested_status.toStdString(), "unreachable");
}

TEST_F(StorageServiceTest, ConnectSucceedsAgainstLoopbackMock)
{
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"}; // test_connection: non-empty response counts as success
    });
    ASSERT_TRUE(server.start());

    const bool ok = service->connect_storage(
        make_config("mock-s3", "s3", "testbucket", QString::fromStdString(server.base_url())));
    EXPECT_TRUE(ok);
    EXPECT_TRUE(service->is_connected("mock-s3"));
    EXPECT_EQ(service->connected_storages(), QStringList{"mock-s3"});
    EXPECT_EQ(connected_count, 1);
    EXPECT_EQ(last_connected_name.toStdString(), "mock-s3");
    EXPECT_EQ(error_count, 0);

    // The connection probe actually reached the loopback server (GET ?max-keys=1)
    const auto reqs = server.requests();
    ASSERT_FALSE(reqs.empty());
    EXPECT_EQ(reqs.front().first, "GET");
    EXPECT_TRUE(reqs.front().second.find("max-keys=1") != std::string::npos)
        << reqs.front().second;
}

TEST_F(StorageServiceTest, DisconnectClearsStateAndEmits)
{
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service->connect_storage(
        make_config("tmp", "s3", "testbucket", QString::fromStdString(server.base_url()))));

    service->disconnect_storage("tmp");
    EXPECT_EQ(disconnected_count, 1);
    EXPECT_EQ(last_disconnected_name.toStdString(), "tmp");
    EXPECT_FALSE(service->is_connected("tmp"));
    EXPECT_TRUE(service->connected_storages().isEmpty());
}

TEST_F(StorageServiceTest, DisconnectUnknownNameStillEmits)
{
    // Disconnecting an unknown/unconnected name: always emits disconnected (idempotent semantics)
    service->disconnect_storage("ghost");
    EXPECT_EQ(disconnected_count, 1);
    EXPECT_EQ(last_disconnected_name.toStdString(), "ghost");
}

TEST_F(StorageServiceTest, RemoveConfigOnConnectedAlsoDisconnects)
{
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service->connect_storage(
        make_config("doomed", "s3", "testbucket", QString::fromStdString(server.base_url()))));

    service->remove_config("doomed");
    EXPECT_EQ(disconnected_count, 1) << "remove 已连接配置必须先断开";
    EXPECT_FALSE(service->is_connected("doomed"));
    EXPECT_TRUE(service->connected_storages().isEmpty());
    EXPECT_TRUE(service->load_configs().isEmpty());
}

// ---------- Guards with no browser ----------

TEST_F(StorageServiceTest, ListDirectoryWithoutBrowserInvokesEmptyCallbackAndError)
{
    auto outcome = std::make_shared<ListOutcome>();
    service->list_directory("nobody", "/", [outcome](const QList<RemoteResourceInfo>& resources) {
        QMutexLocker lock(&outcome->mutex);
        outcome->invoked = true;
        outcome->resources = resources;
    });

    EXPECT_TRUE(spin_until([&] {
        QMutexLocker lock(&outcome->mutex);
        return outcome->invoked;
    })) << "worker 线程回调必须被调用";
    {
        QMutexLocker lock(&outcome->mutex);
        EXPECT_TRUE(outcome->resources.isEmpty());
    }
    EXPECT_TRUE(spin_until([&] { return error_count > 0; }));
    EXPECT_EQ(last_error_name.toStdString(), "nobody");
    EXPECT_EQ(last_error_message.toStdString(), "Browser not connected");
}

TEST_F(StorageServiceTest, UploadWithoutBrowserInvokesQueuedFailureCallback)
{
    bool invoked = false;
    bool success = true;
    QString message;
    service->upload_file("nobody", "/tmp/falcon-up-src.bin", "/remote/x.bin",
                         [&](bool ok, const QString& msg) {
                             invoked = true;
                             success = ok;
                             message = msg;
                         });

    EXPECT_TRUE(spin_until([&] { return invoked; })) << "回调经 QueuedConnection 必须送达";
    EXPECT_FALSE(success);
    EXPECT_EQ(message.toStdString(), "Browser not connected");
    EXPECT_TRUE(spin_until([&] { return error_count > 0; }));
    EXPECT_EQ(last_error_name.toStdString(), "nobody");
}

TEST_F(StorageServiceTest, ResourceOperationsWithoutBrowserReturnDefaults)
{
    const RemoteResourceInfo info = service->get_resource_info("nobody", "/a.txt");
    EXPECT_TRUE(info.name.isEmpty());
    EXPECT_EQ(info.size, qint64(0));
    EXPECT_TRUE(info.type.isEmpty());

    EXPECT_FALSE(service->create_directory("nobody", "/dir"));
    EXPECT_FALSE(service->remove_resource("nobody", "/dir"));
    EXPECT_FALSE(service->rename_resource("nobody", "/a", "/b"));
    EXPECT_FALSE(service->copy_resource("nobody", "/a", "/b"));
    EXPECT_TRUE(service->get_quota_info("nobody").isEmpty());
}

// ---------- Download URL construction (signal-only, offline) ----------

TEST_F(StorageServiceTest, RequestDownloadBuildsProtocolUrls)
{
    struct Row {
        const char* protocol;
        const char* expected_url;
    };
    const Row rows[] = {
        {"s3", "s3://media/data/a.bin"},
        {"oss", "oss://media/data/a.bin"},
        {"cos", "cos://media/data/a.bin"},
        {"kodo", "kodo://media/data/a.bin"},
        {"qiniu", "kodo://media/data/a.bin"}, // qiniu normalizes to kodo scheme
        {"upyun", "upyun://media/data/a.bin"},
        {"foobar", "foobar://media/data/a.bin"}, // unknown protocol uses scheme verbatim
    };
    for (const Row& row : rows) {
        service->save_config(make_config(QString("cfg-") + row.protocol, row.protocol, "media"));
        service->request_download(QString("cfg-") + row.protocol, "/data/a.bin", "/tmp/out.bin");
        ASSERT_EQ(download_requested_count, 1) << "protocol: " << row.protocol;
        EXPECT_EQ(last_download_url.toStdString(), row.expected_url) << "protocol: " << row.protocol;
        EXPECT_EQ(last_download_local.toStdString(), "/tmp/out.bin");
        download_requested_count = 0;
    }

    // WebDAV family: endpoint rewritten to dav(s):// plus remote path (WebDavUrlParser data plane)
    service->save_config(
        make_config("cfg-webdav-ep", "webdav", "testbucket", "http://media:5005/dav"));
    service->request_download("cfg-webdav-ep", "/data/a.bin", "/tmp/out.bin");
    ASSERT_EQ(download_requested_count, 1);
    EXPECT_EQ(last_download_url.toStdString(), "dav://media:5005/dav/data/a.bin");
    EXPECT_EQ(last_download_local.toStdString(), "/tmp/out.bin");
}

// ---------- Directory listing against loopback mock ----------

TEST_F(StorageServiceTest, ListDirectoryMapsContentsAndFiltersHidden)
{
    // Three Contents entries: two visible, one hidden; name=basename, path=key, size passed through
    static const std::string kListBody = R"({"Contents":[
        {"Key":"docs/readme.md","Size":100,"LastModified":"2026-01-01T00:00:00Z","ETag":"\"e1\""},
        {"Key":"data.csv","Size":2048,"LastModified":"2026-01-02T00:00:00Z","ETag":"\"e2\""},
        {"Key":".hidden","Size":7,"LastModified":"2026-01-03T00:00:00Z","ETag":"\"e3\""}
    ]})";
    MockHttpServer server([&](const std::string&, const std::string& path) {
        if (path.find("list-type=2") != std::string::npos) {
            return MockHttpServer::Response{200, kListBody};
        }
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service->connect_storage(
        make_config("listed", "s3", "testbucket", QString::fromStdString(server.base_url()))));

    auto outcome = std::make_shared<ListOutcome>();
    service->list_directory("listed", "/", [outcome](const QList<RemoteResourceInfo>& resources) {
        QMutexLocker lock(&outcome->mutex);
        outcome->invoked = true;
        outcome->resources = resources;
    });

    ASSERT_TRUE(spin_until([&] {
        QMutexLocker lock(&outcome->mutex);
        return outcome->invoked;
    })) << "列举回调必须被调用";

    QList<RemoteResourceInfo> resources;
    {
        QMutexLocker lock(&outcome->mutex);
        resources = outcome->resources;
    }
    // show_hidden=false (fixed by bridge layer) + ascending name order
    ASSERT_EQ(resources.size(), 2);
    EXPECT_EQ(resources[0].name.toStdString(), "data.csv");
    EXPECT_EQ(resources[0].path.toStdString(), "data.csv");
    EXPECT_EQ(resources[0].size, qint64(2048));
    EXPECT_EQ(resources[0].type.toStdString(), "file");
    EXPECT_FALSE(resources[0].is_hidden);
    EXPECT_EQ(resources[1].name.toStdString(), "readme.md");
    EXPECT_EQ(resources[1].path.toStdString(), "docs/readme.md");
    EXPECT_EQ(resources[1].size, qint64(100));
    EXPECT_EQ(resources[1].type.toStdString(), "file");

    // directory_loaded signal and callback share the same source (worker emit -> queued delivery)
    EXPECT_TRUE(spin_until([&] { return directory_loaded_count > 0; }));
    EXPECT_EQ(last_loaded_path.toStdString(), "/");
    EXPECT_EQ(last_loaded_resources.size(), 2);

    // Request reached the loopback server with the ListObjectsV2 marker
    bool saw_list = false;
    for (const auto& [method, path] : server.requests()) {
        if (path.find("list-type=2") != std::string::npos) {
            saw_list = true;
            EXPECT_EQ(method, "GET");
        }
    }
    EXPECT_TRUE(saw_list) << "ListObjectsV2 请求必须真实到达回环服务器";
}

TEST_F(StorageServiceTest, UploadWithoutRemoteWriteReportsUnsupported)
{
    // OSS represents a browser without upload support (loopback endpoint; S3 already
    // gained write support in UI-CLOUD-002 and is no longer the unsupported sample)
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service->connect_storage(
        make_config("ossbox", "oss", "testbucket", QString::fromStdString(server.base_url()))));
    EXPECT_FALSE(service->upload_supported("ossbox"));

    // todo UI-CLOUD-001: with a real local file and connected browser, an unwritten remote must
    // explicitly report failure/unsupported (the old stub hardcoded success and refreshed). Callback via QueuedConnection.
    QTemporaryDir src_dir;
    const QString src = src_dir.filePath("falcon-up-src.bin");
    {
        QFile file(src);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        file.write("payload", 7);
    }

    bool invoked = false;
    bool success = true;
    QString message;
    service->upload_file("ossbox", src, "/remote/x.bin",
                         [&](bool ok, const QString& msg) {
                             invoked = true;
                             success = ok;
                             message = msg;
                         });

    EXPECT_TRUE(spin_until([&] { return invoked; }));
    EXPECT_FALSE(success);
    EXPECT_EQ(message.toStdString(),
              "Upload is not supported by the current storage interface");
    EXPECT_TRUE(spin_until([&] { return error_count > 0; }));
    EXPECT_EQ(last_error_name.toStdString(), "ossbox");
    EXPECT_EQ(last_error_message.toStdString(),
              "Upload is not supported by the current storage interface");
    // No remote write = no fake refresh signal (the old stub emitted directory_loaded)
    EXPECT_EQ(directory_loaded_count, 0);
    // Zero remote writes: the loopback server must receive no upload requests
    for (const auto& [method, path] : server.requests()) {
        EXPECT_NE(method, "PUT") << path;
    }
}

TEST_F(StorageServiceTest, UploadUploadsFileThroughS3AndListsBack)
{
    // todo UI-CLOUD-002 acceptance: real service upload -> PUT body byte-exact to local
    // file (including NUL) -> re-list the directory to read back that object (same size). Callback via
    // QueuedConnection, zero error signals.
    static const std::string payload = std::string("bin\0ary!", 8);
    static const std::string kListBody =
        R"({"Contents":[{"Key":"docs/falcon-up.bin","Size":)" +
        std::to_string(payload.size()) +
        R"(,"LastModified":"2026-12-03T00:00:00Z","ETag":"\"u1\""}]})";
    MockHttpServer server([](const std::string& method, const std::string& path) {
        if (method == "PUT") {
            return MockHttpServer::Response{201, ""};
        }
        if (path.find("list-type=2") != std::string::npos) {
            return MockHttpServer::Response{200, kListBody};
        }
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service->connect_storage(
        make_config("s3up", "s3", "testbucket", QString::fromStdString(server.base_url()))));
    EXPECT_TRUE(service->upload_supported("s3up"));

    QTemporaryDir src_dir;
    const QString src = src_dir.filePath("falcon-up-src.bin");
    {
        QFile file(src);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(payload.data(),
                             static_cast<qint64>(payload.size())),
                  static_cast<qint64>(payload.size()));
    }

    bool invoked = false;
    bool success = false;
    QString message = QStringLiteral("untouched");
    service->upload_file("s3up", src, "docs/falcon-up.bin",
                         [&](bool ok, const QString& msg) {
                             invoked = true;
                             success = ok;
                             message = msg;
                         });

    EXPECT_TRUE(spin_until([&] { return invoked; }));
    EXPECT_TRUE(success);
    EXPECT_TRUE(message.isEmpty());

    // PUT body byte-exact to local file (CURLOPT_POSTFIELDSIZE pins NUL safety)
    bool saw_put = false;
    const auto reqs = server.requests();
    const auto bodies = server.bodies();
    ASSERT_EQ(reqs.size(), bodies.size());
    for (size_t i = 0; i < reqs.size(); ++i) {
        if (reqs[i].first == "PUT") {
            saw_put = true;
            EXPECT_NE(reqs[i].second.find("/testbucket/docs/falcon-up.bin"),
                      std::string::npos)
                << reqs[i].second;
            EXPECT_EQ(bodies[i], payload) << "body size " << bodies[i].size();
        }
    }
    EXPECT_TRUE(saw_put) << "服务层上传必须发出真实 PUT";

    // Zero error signals on the success path
    EXPECT_EQ(error_count, 0);

    // Re-list readback: the uploaded object appears with name/path/size
    auto outcome = std::make_shared<ListOutcome>();
    service->list_directory("s3up", "docs",
                            [outcome](const QList<RemoteResourceInfo>& resources) {
                                QMutexLocker lock(&outcome->mutex);
                                outcome->invoked = true;
                                outcome->resources = resources;
                            });
    ASSERT_TRUE(spin_until([&] {
        QMutexLocker lock(&outcome->mutex);
        return outcome->invoked;
    })) << "列举回调必须被调用";
    QList<RemoteResourceInfo> resources;
    {
        QMutexLocker lock(&outcome->mutex);
        resources = outcome->resources;
    }
    ASSERT_EQ(resources.size(), 1);
    EXPECT_EQ(resources[0].name.toStdString(), "falcon-up.bin");
    EXPECT_EQ(resources[0].path.toStdString(), "docs/falcon-up.bin");
    EXPECT_EQ(resources[0].size, static_cast<qint64>(payload.size()));
}

TEST_F(StorageServiceTest, UploadUploadsFileThroughWebDavAndListsBack)
{
    // todo UI-CLOUD-003 acceptance: real WebDAV service PUT (byte-exact body including NUL)
    // -> re-list (PROPFIND) to read back the object. Endpoint rewritten to dav:// scheme,
    // credentials reuse access/secret fields (username/password).
    static const std::string payload = std::string("bin\0ary!", 8);
    MockHttpServer server([&](const std::string& method, const std::string& path) {
        if (method == "PUT") {
            return MockHttpServer::Response{201, ""};
        }
        if (method == "PROPFIND" && path == "/") {
            const std::string body =
                "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                "<d:multistatus xmlns:d=\"DAV:\">"
                "<d:response><d:href>/</d:href><d:propstat><d:prop>"
                "<d:resourcetype><d:collection/></d:resourcetype>"
                "</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response>"
                "<d:response><d:href>/falcon-dav-up.bin</d:href>"
                "<d:propstat><d:prop><d:resourcetype/>"
                "<d:getcontentlength>" + std::to_string(payload.size()) +
                "</d:getcontentlength></d:prop>"
                "<d:status>HTTP/1.1 200 OK</d:status></d:propstat>"
                "</d:response></d:multistatus>";
            return MockHttpServer::Response{
                207, body, {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());
    ASSERT_TRUE(service->connect_storage(
        make_config("davup", "webdav", "testbucket",
                    QString::fromStdString(server.base_url()))));
    EXPECT_TRUE(service->upload_supported("davup"));

    QTemporaryDir src_dir;
    const QString src = src_dir.filePath("falcon-dav-up-src.bin");
    {
        QFile file(src);
        ASSERT_TRUE(file.open(QIODevice::WriteOnly));
        ASSERT_EQ(file.write(payload.data(),
                             static_cast<qint64>(payload.size())),
                  static_cast<qint64>(payload.size()));
    }

    bool invoked = false;
    bool success = false;
    service->upload_file("davup", src, "falcon-dav-up.bin",
                         [&](bool ok, const QString& msg) {
                             invoked = true;
                             success = ok;
                             EXPECT_TRUE(msg.isEmpty());
                         });

    EXPECT_TRUE(spin_until([&] { return invoked; }));
    EXPECT_TRUE(success);

    // PUT body byte-exact to local file (POSTFIELDSIZE pins NUL safety); path has no
    // base_path prefix (endpoint connects directly to root)
    bool saw_put = false;
    const auto reqs = server.requests();
    const auto bodies = server.bodies();
    ASSERT_EQ(reqs.size(), bodies.size());
    for (size_t i = 0; i < reqs.size(); ++i) {
        if (reqs[i].first == "PUT") {
            saw_put = true;
            EXPECT_EQ(reqs[i].second, "/falcon-dav-up.bin") << reqs[i].second;
            EXPECT_EQ(bodies[i], payload) << "body size " << bodies[i].size();
        }
    }
    EXPECT_TRUE(saw_put) << "服务层上传必须发出真实 PUT";
    EXPECT_EQ(error_count, 0);

    // Re-list readback: the uploaded object appears with name/path/size
    auto outcome = std::make_shared<ListOutcome>();
    service->list_directory("davup", "/",
                            [outcome](const QList<RemoteResourceInfo>& resources) {
                                QMutexLocker lock(&outcome->mutex);
                                outcome->invoked = true;
                                outcome->resources = resources;
                            });
    ASSERT_TRUE(spin_until([&] {
        QMutexLocker lock(&outcome->mutex);
        return outcome->invoked;
    })) << "列举回调必须被调用";
    QList<RemoteResourceInfo> resources;
    {
        QMutexLocker lock(&outcome->mutex);
        resources = outcome->resources;
    }
    ASSERT_EQ(resources.size(), 1);
    EXPECT_EQ(resources[0].name.toStdString(), "falcon-dav-up.bin");
    EXPECT_EQ(resources[0].path.toStdString(), "falcon-dav-up.bin");
    EXPECT_EQ(resources[0].size, static_cast<qint64>(payload.size()));
}

// ---------- Connection test classification (NAS-004/005) ----------

TEST_F(StorageServiceTest, TestConnectionClassifiesS3Outcomes)
{
    // Success: 200 probe; auth failure: 403; unreachable: closed port - three distinct states
    MockHttpServer ok_server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(ok_server.start());
    service->test_connection(make_config(
        "probe-ok", "s3", "bkt", QString::fromStdString(ok_server.base_url())));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "connected"; }));
    EXPECT_EQ(last_tested_name.toStdString(), "probe-ok");

    MockHttpServer auth_server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{
            403, "<Error><Code>AccessDenied</Code></Error>"};
    });
    ASSERT_TRUE(auth_server.start());
    last_tested_status.clear();
    service->test_connection(make_config(
        "probe-auth", "s3", "bkt", QString::fromStdString(auth_server.base_url())));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "auth_rejected"; }));

    last_tested_status.clear();
    service->test_connection(
        make_config("probe-dead", "s3", "bkt", "http://127.0.0.1:1"));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "unreachable"; }));
}

TEST_F(StorageServiceTest, TestConnectionClassifiesWebDavOutcomes)
{
    // Success: 207 multistatus; auth failure: 401 (credentials rejected)
    MockHttpServer ok_server([](const std::string& method, const std::string&) {
        if (method == "PROPFIND") {
            return MockHttpServer::Response{
                207, "<?xml version=\"1.0\" encoding=\"utf-8\"?>"
                     "<d:multistatus xmlns:d=\"DAV:\"></d:multistatus>",
                {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(ok_server.start());
    service->test_connection(make_config(
        "probe-dav", "webdav", "testbucket",
        QString::fromStdString(ok_server.base_url())));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "connected"; }));

    MockHttpServer auth_server([](const std::string& method, const std::string&) {
        if (method == "PROPFIND") {
            return MockHttpServer::Response{
                401, "", {{"WWW-Authenticate", "Basic realm=\"dav\""}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(auth_server.start());
    last_tested_status.clear();
    service->test_connection(make_config(
        "probe-dav-auth", "webdav", "testbucket",
        QString::fromStdString(auth_server.base_url())));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "auth_rejected"; }));
}

TEST_F(StorageServiceTest, TestConnectionUnsupportedProtocolAndMissingBucketFail)
{
    // Non-browser-factory protocol: failed (zero network); S3 without bucket: failed (zero network)
    service->test_connection(make_config("probe-smb", "smb", "share"));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "failed"; }));

    last_tested_status.clear();
    service->test_connection(
        make_config("probe-nb", "s3", "", "http://127.0.0.1:1"));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "failed"; }));
}

TEST_F(StorageServiceTest, TestConnectionIsPureProbeAndLeavesNoRegistryState)
{
    // Pure probe: no browser registration, no config entry, no connected/error signals
    MockHttpServer server([](const std::string&, const std::string&) {
        return MockHttpServer::Response{200, "{}"};
    });
    ASSERT_TRUE(server.start());
    service->test_connection(make_config(
        "probe-only", "s3", "bkt", QString::fromStdString(server.base_url())));
    EXPECT_TRUE(spin_until([&] { return last_tested_status == "connected"; }));

    EXPECT_EQ(connected_count, 0);
    EXPECT_EQ(error_count, 0);
    EXPECT_TRUE(service->connected_storages().isEmpty());
    EXPECT_FALSE(service->is_connected("probe-only"));
}

TEST_F(StorageServiceTest, DestroyDrainsInFlightListDirectoryWorkers)
{
    // A slow loopback PROPFIND keeps the QtConcurrent list_directory worker
    // holding Impl::browser_mutex. Destroying StorageService while that worker
    // is active must wait for it; otherwise Impl mutexes are destroyed locked
    // ("QMutex: destroying locked mutex" and heap corruption at process exit).
    std::atomic<int> propfind_count{0};
    MockHttpServer server([&propfind_count](const std::string& method, const std::string&) {
        if (method == "PROPFIND") {
            ++propfind_count;
            QThread::msleep(60);
            return MockHttpServer::Response{
                207,
                R"(<?xml version="1.0" encoding="utf-8"?><d:multistatus xmlns:d="DAV:"></d:multistatus>)",
                {{"Content-Type", "application/xml"}}};
        }
        return MockHttpServer::Response{204, ""};
    });
    ASSERT_TRUE(server.start());

    ASSERT_TRUE(service->connect_storage(make_config(
        "teardown-dav", "webdav", "testbucket",
        QString::fromStdString(server.base_url()))));
    service->list_directory(QStringLiteral("teardown-dav"), QStringLiteral("/"), nullptr);
    // Tear down immediately without waiting for directory_loaded so the worker
    // is still inside the PROPFIND handler when ~StorageService runs.
    service.reset();
    EXPECT_GE(propfind_count.load(), 2);
    server.stop();
}

int main(int argc, char** argv)
{
    // QSettings isolation: IniFormat UserScope redirected to a temp dir (alive for main's lifetime),
    // org/app names set before the first QSettings construction - StorageService's constructor
    // calls load_configs, so setting them later would have no effect
    static QTemporaryDir settings_dir;
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, settings_dir.path());
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QCoreApplication app(argc, argv);
    QCoreApplication::setOrganizationName("falcon-desktop-tests");
    QCoreApplication::setApplicationName("storage-service-test");
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
