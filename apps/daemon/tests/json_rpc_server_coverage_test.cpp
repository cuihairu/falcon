#include "json_rpc_server_coverage_test_common.hpp"
#include <falcon/task_files/trash_store.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <algorithm>
#include <vector>

namespace {

// ===========================================================================
// Start / stop lifecycle
// ===========================================================================

TEST(JsonRpcLifecycleTest, StartWithNullEngineFails) {
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(nullptr, cfg);
    EXPECT_FALSE(server.start());
    server.stop();
}

TEST(JsonRpcLifecycleTest, StartTwiceReturnsTrue) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());
    const uint16_t first_port = server.port();
    EXPECT_TRUE(server.start());
    EXPECT_EQ(server.port(), first_port);
    server.stop();
}

TEST(JsonRpcLifecycleTest, StartWithInvalidBindAddressFails) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.bind_address = "not-an-ip-address";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    EXPECT_FALSE(server.start());
    server.stop();
}

TEST(JsonRpcLifecycleTest, StartWithOutOfRangeAddressFails) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.bind_address = "999.999.999.999";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    EXPECT_FALSE(server.start());
    server.stop();
}

TEST(JsonRpcLifecycleTest, StopWithoutStartIsSafe) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    server.stop();
    server.stop();
}

TEST(JsonRpcLifecycleTest, ServerIsReusableAfterStop) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());
    server.stop();
    EXPECT_TRUE(server.start());

    auto resp = raw_request(server.port(), make_http_post(
        json{{"jsonrpc", "2.0"}, {"id", 7}, {"method", "falcon.daemon.version"}, {"params", json::array()}}.dump()));
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    auto parsed = json::parse(*body);
    EXPECT_EQ(parsed["id"], 7);
    EXPECT_EQ(parsed["result"]["version"], "0.1.0");
    server.stop();
}

// ===========================================================================
// HTTP protocol layer
// ===========================================================================

TEST_F(JsonRpcCoverageTest, OptionsRequestReturns204) {
    start_server();
    auto resp = raw_request(port(), "OPTIONS /jsonrpc HTTP/1.1\r\nHost: x\r\n\r\n");
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("HTTP/1.1 204"), std::string::npos) << *resp;
    EXPECT_EQ(resp->find("method not allowed"), std::string::npos);
}

TEST_F(JsonRpcCoverageTest, GetRequestReturns405) {
    start_server();
    auto resp = raw_request(port(), "GET /jsonrpc HTTP/1.1\r\nHost: x\r\n\r\n");
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("HTTP/1.1 405"), std::string::npos) << *resp;
    EXPECT_NE(resp->find("method not allowed"), std::string::npos);
}

TEST_F(JsonRpcCoverageTest, PutRequestReturns405) {
    start_server();
    auto resp = raw_request(port(), "PUT /jsonrpc HTTP/1.1\r\nHost: x\r\nContent-Length: 0\r\n\r\n");
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("HTTP/1.1 405"), std::string::npos) << *resp;
}

TEST_F(JsonRpcCoverageTest, UnknownPathReturns404) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto resp = raw_request(port(), make_http_post(req.dump(), "/nope"));
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("HTTP/1.1 404"), std::string::npos) << *resp;
    EXPECT_NE(resp->find("not found"), std::string::npos);
}

TEST_F(JsonRpcCoverageTest, PostRootPathIsAccepted) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto resp = raw_request(port(), make_http_post(req.dump(), "/"));
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    auto parsed = json::parse(*body);
    EXPECT_EQ(parsed["result"]["version"], "0.1.0");
}

TEST_F(JsonRpcCoverageTest, CorsHeadersWhenAllowOriginAll) {
    cfg_.allow_origin_all = true;
    start_server();

    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto resp = raw_request(port(), make_http_post(req.dump()));
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("Access-Control-Allow-Origin: *"), std::string::npos) << *resp;

    auto preflight = raw_request(port(), "OPTIONS /jsonrpc HTTP/1.1\r\nHost: x\r\n\r\n");
    ASSERT_TRUE(preflight.has_value());
    EXPECT_NE(preflight->find("HTTP/1.1 204"), std::string::npos) << *preflight;
    EXPECT_NE(preflight->find("Access-Control-Allow-Origin: *"), std::string::npos) << *preflight;
}

TEST_F(JsonRpcCoverageTest, NoCorsHeadersByDefault) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto resp = raw_request(port(), make_http_post(req.dump()));
    ASSERT_TRUE(resp.has_value());
    EXPECT_EQ(to_lowercase(*resp).find("access-control-allow-origin"), std::string::npos) << *resp;
}

TEST_F(JsonRpcCoverageTest, HeaderNamesAreCaseInsensitive) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 9}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    const std::string body = req.dump();
    std::string http;
    http += "POST /jsonrpc HTTP/1.1\r\n";
    http += "HOST: 127.0.0.1\r\n";
    http += "CONTENT-TYPE: application/json\r\n";
    http += "CONNECTION: close\r\n";
    http += "CONTENT-LENGTH: " + std::to_string(body.size()) + "\r\n\r\n";
    http += body;

    auto resp = raw_request(port(), http);
    ASSERT_TRUE(resp.has_value());
    auto body_out = extract_body(*resp);
    ASSERT_TRUE(body_out.has_value());
    auto parsed = json::parse(*body_out);
    EXPECT_EQ(parsed["result"]["version"], "0.1.0");
}

TEST_F(JsonRpcCoverageTest, FragmentedRequestIsReassembled) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 11}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    const std::string http = make_http_post(req.dump());

    ScopedFd fd = connect_loopback(port());
    ASSERT_GE(fd.fd, 0);
    for (char c : http) {
        ASSERT_TRUE(send_all(fd.fd, std::string(1, c)));
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    auto resp = recv_all(fd.fd);
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    auto parsed = json::parse(*body);
    EXPECT_EQ(parsed["result"]["version"], "0.1.0");
}

TEST_F(JsonRpcCoverageTest, MalformedRequestLineGetsNoResponse) {
    start_server();
    auto resp = raw_request(port(), "\r\n\r\n");
    if (resp.has_value()) {
        EXPECT_EQ(resp->size(), std::size_t{0});
    }
}

TEST_F(JsonRpcCoverageTest, RequestLineWithoutPathGetsNoResponse) {
    start_server();
    auto resp = raw_request(port(), "GARBAGE\r\nHost: x\r\n\r\n");
    if (resp.has_value()) {
        EXPECT_EQ(resp->size(), std::size_t{0});
    }
}

TEST_F(JsonRpcCoverageTest, ImmediateDisconnectDoesNotBreakServer) {
    start_server();
    {
        ScopedFd fd = connect_loopback(port());
        ASSERT_GE(fd.fd, 0);
    }
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto resp = raw_request(port(), make_http_post(req.dump()));
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    EXPECT_EQ(json::parse(*body)["result"]["version"], "0.1.0");
}

TEST_F(JsonRpcCoverageTest, TruncatedBodyGetsNoResponse) {
    start_server();
    std::string http;
    http += "POST /jsonrpc HTTP/1.1\r\nHost: x\r\nContent-Length: 100\r\n\r\n";
    http += "short";
    auto resp = raw_request(port(), http);
    if (resp.has_value()) {
        EXPECT_EQ(resp->size(), std::size_t{0});
    }
}

TEST_F(JsonRpcCoverageTest, GarbageContentLengthFallsBackToZero) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    const std::string body = req.dump();
    std::string http;
    http += "POST /jsonrpc HTTP/1.1\r\nHost: x\r\n";
    http += "Content-Length: not-a-number\r\n\r\n";
    http += body;

    auto resp = raw_request(port(), http);
    ASSERT_TRUE(resp.has_value());
    auto body_out = extract_body(*resp);
    ASSERT_TRUE(body_out.has_value());
    auto parsed = json::parse(*body_out);
    // Body was ignored (content length unparseable -> 0) -> empty body -> parse error.
    EXPECT_EQ(parsed["error"]["code"], -32700);
}

TEST_F(JsonRpcCoverageTest, ResponseIncludesServerHeaders) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto resp = raw_request(port(), make_http_post(req.dump()));
    ASSERT_TRUE(resp.has_value());
    EXPECT_NE(resp->find("Server: falcon-daemon"), std::string::npos) << *resp;
    EXPECT_NE(resp->find("Connection: close"), std::string::npos) << *resp;
    EXPECT_NE(resp->find("Content-Length: "), std::string::npos) << *resp;
}

// ===========================================================================
// JSON-RPC envelope validation
// ===========================================================================

TEST_F(JsonRpcCoverageTest, InvalidJsonIsParseError) {
    start_server();
    auto resp = raw_request(port(), make_http_post("{this is not json"));
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    auto parsed = json::parse(*body);
    EXPECT_EQ(parsed["error"]["code"], -32700);
}

TEST_F(JsonRpcCoverageTest, EmptyBodyIsParseError) {
    start_server();
    auto resp = raw_request(port(), make_http_post(""));
    ASSERT_TRUE(resp.has_value());
    auto body = extract_body(*resp);
    ASSERT_TRUE(body.has_value());
    auto parsed = json::parse(*body);
    EXPECT_EQ(parsed["error"]["code"], -32700);
}

TEST_F(JsonRpcCoverageTest, ArrayRequestIsInvalid) {
    start_server();
    auto parsed = roundtrip(json::array({json{"jsonrpc", "2.0"}}));
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, StringRequestIsInvalid) {
    start_server();
    auto parsed = roundtrip(json("hello"));
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, NumberRequestIsInvalid) {
    start_server();
    auto parsed = roundtrip(json(42));
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, MissingMethodIsInvalidRequest) {
    start_server();
    auto parsed = roundtrip(json{{"jsonrpc", "2.0"}, {"id", 1}, {"params", json::array()}});
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, EmptyMethodIsInvalidRequest) {
    start_server();
    auto parsed = roundtrip(
        json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", ""}, {"params", json::array()}});
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, StringParamsIsInvalidRequest) {
    start_server();
    auto parsed = roundtrip(
        json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", "oops"}});
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, NumberParamsIsInvalidRequest) {
    start_server();
    auto parsed = roundtrip(
        json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}, {"params", 5}});
    EXPECT_EQ(parsed["error"]["code"], -32600);
}

TEST_F(JsonRpcCoverageTest, MissingParamsDefaultsToArray) {
    start_server();
    auto parsed = roundtrip(json{{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.daemon.version"}});
    EXPECT_EQ(parsed["result"]["version"], "0.1.0");
}

TEST_F(JsonRpcCoverageTest, OnlyFalconTaskMethodsAreExposed) {
    start_server();
    const auto methods = call("system.listMethods", json::array()).at("result");
    for (const auto& method : methods) {
        EXPECT_NE(method.get<std::string>().find("aria2."), 0u);
    }
    for (const char* removed : {"aria2.addUri", "aria2.getVersion", "aria2.saveSession",
                                "aria2.forcePause", "aria2.tellStatus"}) {
        EXPECT_EQ(call(removed, json::array()).at("error").at("code"), -32601);
    }
}

TEST_F(JsonRpcCoverageTest, FalconNativeTaskContractMatchesClientMethods) {
    start_server();
    const auto listed = call("system.listMethods", json::array()).at("result");
    const std::vector<std::string> client_methods{
        // Desktop, browser extension, MCP, web console and LuCI task flows.
        "falcon.task.create", "falcon.task.get", "falcon.task.pause",
        "falcon.task.resume", "falcon.task.cancel", "falcon.task.active",
        "falcon.task.waiting", "falcon.task.stopped", "falcon.task.files",
        "falcon.task.sources", "falcon.task.options", "falcon.task.pauseAll",
        "falcon.task.resumeAll", "falcon.task.setPriority",
    };
    for (const auto& method : client_methods) {
        EXPECT_NE(std::find(listed.begin(), listed.end(), method), listed.end())
            << "client method missing from system.listMethods: " << method;
    }

    for (const auto& method : listed) {
        const auto name = method.get<std::string>();
        EXPECT_FALSE(name.compare(0, 6, "aria2.") == 0)
            << "legacy alias exposed: " << name;
    }
    for (const char* legacy : {"aria2.addUri", "aria2.tellStatus", "aria2.pause",
                               "aria2.unpause", "aria2.forcePause", "aria2.remove"}) {
        const auto response = call(legacy, json::array());
        ASSERT_TRUE(response.contains("error")) << legacy << ": " << response.dump();
        EXPECT_EQ(response.at("error").at("code"), -32601) << legacy;
    }
}

TEST_F(JsonRpcCoverageTest, UnknownMethodIsMethodNotFound) {
    start_server();
    auto parsed = call("no.such.method", json::array());
    EXPECT_EQ(parsed["error"]["code"], -32601);
    EXPECT_NE(parsed["error"]["message"].get<std::string>().find("Method not found"), std::string::npos);
}

TEST_F(JsonRpcCoverageTest, NotificationHasNullId) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto parsed = roundtrip(req);
    EXPECT_TRUE(parsed.contains("result"));
    EXPECT_TRUE(parsed["id"].is_null());
}

TEST_F(JsonRpcCoverageTest, StringIdIsEchoed) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", "my-id"}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto parsed = roundtrip(req);
    EXPECT_EQ(parsed["id"], "my-id");
}

TEST_F(JsonRpcCoverageTest, NumericIdIsEchoed) {
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 42}, {"method", "falcon.daemon.version"}, {"params", json::array()}};
    auto parsed = roundtrip(req);
    EXPECT_EQ(parsed["id"], 42);
}

// ===========================================================================
// system.* methods
// ===========================================================================

TEST_F(JsonRpcCoverageTest, ListMethodsContainsAllRpcMethods) {
    start_server();
    auto parsed = call("system.listMethods", json::array());
    ASSERT_TRUE(parsed.contains("result"));
    auto& arr = parsed["result"];
    ASSERT_TRUE(arr.is_array());

    for (const char* name : {"falcon.task.create",
                             "falcon.task.pause",
                             "falcon.task.pauseAll",
                             "falcon.task.resume",
                             "falcon.task.resumeAll",
                             "falcon.task.cancel",
                             "falcon.daemon.shutdown",
                             "falcon.task.get",
                             "falcon.task.active",
                             "falcon.task.waiting",
                             "falcon.task.stopped",
                             "falcon.task.files",
                             "falcon.task.sources",
                             "falcon.task.options",
                             "falcon.daemon.options",
                             "falcon.daemon.configure",
                             "falcon.daemon.stats",
                             "falcon.daemon.version",
                             "falcon.daemon.session",
                             "falcon.history.clear",
                             "falcon.history.remove",
                             "system.listMethods",
                             "system.multicall",
                             "falcon.stopSeeding",
                             "falcon.renameTask",
                             "falcon.moveTask",
                             "falcon.trashTask",
                             "falcon.trashList",
                             "falcon.trashRestore",
                             "falcon.trashPurge",
                             "falcon.trashClear",
                             "falcon.swarm.status",
                             "falcon.swarm.setShare"}) {
        bool found = false;
        for (const auto& m : arr) {
            if (m.is_string() && m.get<std::string>() == name) found = true;
        }
        EXPECT_TRUE(found) << "missing " << name;
    }
}

TEST_F(JsonRpcCoverageTest, GetVersion) {
    start_server();
    auto parsed = call("falcon.daemon.version", json::array());
    ASSERT_TRUE(parsed.contains("result"));
    EXPECT_EQ(parsed["result"]["version"], "0.1.0");
    ASSERT_TRUE(parsed["result"]["enabledFeatures"].is_array());
    bool has_jsonrpc = false;
    for (const auto& f : parsed["result"]["enabledFeatures"]) {
        if (f == "jsonrpc") has_jsonrpc = true;
    }
    EXPECT_TRUE(has_jsonrpc);

    // SNIFF-002: 扩展必须能读到与当前二进制一致的媒体能力，而不是
    // 按 URL/约定假定插件已编译进来。
    ASSERT_TRUE(parsed["result"].contains("mediaCapabilities"));
    const auto& media = parsed["result"]["mediaCapabilities"];
    ASSERT_TRUE(media.contains("hlsMasterPlaylist"));
    ASSERT_TRUE(media.contains("extensionlessHlsPlaylist"));
    ASSERT_TRUE(media.contains("dashTrackSelection"));
    ASSERT_TRUE(media.contains("extensionlessDashPlaylist"));
    EXPECT_TRUE(media["hlsMasterPlaylist"].is_boolean());
    EXPECT_TRUE(media["extensionlessHlsPlaylist"].is_boolean());
    EXPECT_TRUE(media["dashTrackSelection"].is_boolean());
    EXPECT_TRUE(media["extensionlessDashPlaylist"].is_boolean());
}

TEST_F(JsonRpcCoverageTest, MulticallInvalidParams) {
    start_server();
    // params not an array of arrays
    auto parsed = call("system.multicall", json::array({"not-an-array"}));
    EXPECT_EQ(parsed["error"]["code"], -32602);

    // empty params
    parsed = call("system.multicall", json::array());
    EXPECT_EQ(parsed["error"]["code"], -32602);

    // object params rejected by the dispatcher
    parsed = call("system.multicall", json::object());
    EXPECT_EQ(parsed["error"]["code"], -32602);
}

TEST_F(JsonRpcCoverageTest, MulticallEmptyCallList) {
    start_server();
    auto parsed = call("system.multicall", json::array({json::array()}));
    ASSERT_TRUE(parsed.contains("result"));
    EXPECT_TRUE(parsed["result"].is_array());
    EXPECT_EQ(parsed["result"].size(), std::size_t{0});
}

TEST_F(JsonRpcCoverageTest, MulticallMixedResults) {
    start_server();
    json calls = json::array({
        json{{"methodName", "falcon.daemon.version"}, {"params", json::array()}},
        json{{"methodName", "system.listMethods"}, {"params", json::array()}},
        json{{"methodName", "no.such.method"}, {"params", json::array()}},
        json{{"not-a-call", true}},
        json{{"methodName", "falcon.task.pause"}, {"params", json::array({123})}},
    });
    auto parsed = call("system.multicall", json::array({calls}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    auto& results = parsed["result"];
    ASSERT_TRUE(results.is_array());
    ASSERT_EQ(results.size(), std::size_t{5});

    // Success results are wrapped in a one-element array (xmlrpc multicall convention).
    ASSERT_TRUE(results[0].is_array());
    EXPECT_EQ(results[0][0]["version"], "0.1.0");
    ASSERT_TRUE(results[1].is_array());
    EXPECT_GT(results[1][0].size(), std::size_t{0});

    // Errors are returned as {"code", "message"} objects.
    EXPECT_EQ(results[2]["code"], -32601);
    EXPECT_EQ(results[3]["code"], -32600);
    EXPECT_EQ(results[4]["code"], -32602);
}

TEST_F(JsonRpcCoverageTest, MulticallInnerTokenIsStripped) {
    cfg_.secret = "topsecret";
    start_server();

    json calls = json::array({
        json{{"methodName", "falcon.daemon.version"}, {"params", json::array({"token:topsecret"})}},
        json{{"methodName", "falcon.daemon.version"}, {"params", json::array()}},
    });
    auto parsed = call("system.multicall",
                       json::array({std::string("token:topsecret"), calls}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    ASSERT_EQ(parsed["result"].size(), std::size_t{2});
    EXPECT_EQ(parsed["result"][0][0]["version"], "0.1.0");
    EXPECT_EQ(parsed["result"][1][0]["version"], "0.1.0");
}

// ===========================================================================
// Token authentication
// ===========================================================================

TEST_F(JsonRpcCoverageTest, SecretWrongTokenIsUnauthorized) {
    cfg_.secret = "s3cr3t";
    start_server();

    auto parsed = call("system.listMethods", json::array({"token:wrong"}));
    EXPECT_EQ(parsed["error"]["code"], -32001);

    // First param must be a string when a secret is configured.
    parsed = call("system.listMethods", json::array({123}));
    EXPECT_EQ(parsed["error"]["code"], -32001);

    // Empty params with a secret configured is unauthorized as well.
    parsed = call("system.listMethods", json::array());
    EXPECT_EQ(parsed["error"]["code"], -32001);

    // Correct token works.
    parsed = call("system.listMethods", json::array({"token:s3cr3t"}));
    EXPECT_TRUE(parsed.contains("result"));
}

TEST_F(JsonRpcCoverageTest, SecretWithObjectParamsIsUnauthorized) {
    cfg_.secret = "s3cr3t";
    start_server();
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "system.listMethods"}, {"params", json::object()}};
    auto parsed = roundtrip(req);
    EXPECT_EQ(parsed["error"]["code"], -32001);
}

// ===========================================================================
// falcon.daemon.stats
// ===========================================================================

TEST_F(JsonRpcCoverageTest, GlobalStatEmptyEngine) {
    start_server();
    auto parsed = call("falcon.daemon.stats", json::array());
    ASSERT_TRUE(parsed.contains("result"));
    EXPECT_EQ(parsed["result"]["numActive"], "0");
    EXPECT_EQ(parsed["result"]["numWaiting"], "0");
    EXPECT_EQ(parsed["result"]["numStopped"], "0");
    EXPECT_EQ(parsed["result"]["numStoppedTotal"], "0");
    EXPECT_EQ(parsed["result"]["downloadSpeed"], "0");
    EXPECT_EQ(parsed["result"]["uploadSpeed"], "0");
}

TEST_F(JsonRpcCoverageTest, GlobalStatCountsTasksByStatus) {
    start_server();

    // Tasks are added directly to the engine (never started) so their
    // statuses are fully deterministic.
    auto t1 = engine_.add_task("test://local/a");  // stays Pending
    auto t2 = engine_.add_task("test://local/b");  // will be paused
    auto t3 = engine_.add_task("test://local/c");  // will be cancelled
    auto t4 = engine_.add_task("test://local/d");  // forced active
    ASSERT_TRUE(t1 && t2 && t3 && t4);
    ASSERT_TRUE(engine_.pause_task(t2->id()));
    ASSERT_TRUE(engine_.cancel_task(t3->id()));
    t4->set_status(falcon::TaskStatus::Downloading);

    auto parsed = call("falcon.daemon.stats", json::array());
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    EXPECT_EQ(parsed["result"]["numActive"], "1");
    EXPECT_EQ(parsed["result"]["numWaiting"], "2");
    EXPECT_EQ(parsed["result"]["numStopped"], "1");
    EXPECT_EQ(parsed["result"]["numStoppedTotal"], "1");
}

// ===========================================================================
// falcon.task.create
// ===========================================================================

TEST_F(JsonRpcCoverageTest, AddUriInvalidParams) {
    start_server();

    // Object params rejected.
    auto parsed = call("falcon.task.create", json::object());
    EXPECT_EQ(parsed["error"]["code"], -32602);

    // Empty params.
    parsed = call("falcon.task.create", json::array());
    EXPECT_EQ(parsed["error"]["code"], -32602);

    // First param must be an array of URIs.
    parsed = call("falcon.task.create", json::array({"http://x"}));
    EXPECT_EQ(parsed["error"]["code"], -32602);

    // Empty URI list.
    parsed = call("falcon.task.create", json::array({json::array()}));
    EXPECT_EQ(parsed["error"]["code"], -32602);

    // URI list with non-string entry -> engine-side type error surfaces as
    // an internal error (dispatch threw, not the JSON parser).
    parsed = call("falcon.task.create", json::array({json::array({42})}));
    EXPECT_EQ(parsed["error"]["code"], -32603);
}

TEST_F(JsonRpcCoverageTest, AddUriUnsupportedProtocol) {
    start_server();
    auto parsed = call("falcon.task.create", json::array({json::array({"unsupported://nowhere/file"})}));
    ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
    // The engine throws for unsupported protocols; dispatch exceptions are
    // reported as internal errors, not parse errors.
    EXPECT_EQ(parsed["error"]["code"], -32603);
}


// parse_numeric_option 的 stoull 溢出捕获分支：超界字符串 → nullopt →
// -32602。
TEST_F(JsonRpcCoverageTest, AddUriNumericOptionOverflowStringRejected) {
    start_server();
    json opts = {{"max-tries", "99999999999999999999999999999999"}};
    auto parsed = call("falcon.task.create",
                       json::array({json::array({"test://local/overflow.bin"}), opts}));
    ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
    EXPECT_EQ(parsed["error"]["code"], -32602);
    EXPECT_NE(parsed["error"]["message"].get<std::string>().find("max-tries"),
              std::string::npos);
}

// falcon.stopSeeding 的无效参数形状 → -32602。
TEST_F(JsonRpcCoverageTest, StopSeedingInvalidParamsReturns32602) {
    start_server();
    for (const auto& params : {json::object(), json::array(), json::array({42})}) {
        auto parsed = call("falcon.stopSeeding", params);
        ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
        EXPECT_EQ(parsed["error"]["code"], -32602);
    }
}

// falcon.stopSeeding：gid 不存在 → code 2（任务未找到）。
TEST_F(JsonRpcCoverageTest, StopSeedingUnknownGidReturnsNotFound) {
    start_server();
    auto parsed = call("falcon.stopSeeding", json::array({"0000000000000abc"}));
    ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
    EXPECT_EQ(parsed["error"]["code"], 2);
}

// falcon.stopSeeding：非做种任务 → code 1（任务不在做种）。
TEST_F(JsonRpcCoverageTest, StopSeedingNonSeedingTaskReturnsError) {
    start_server();
    auto parsed = call("falcon.task.create",
                       json::array({json::array({"test://local/nonseed.bin"}),
                                    json{{"dir", falcon_test_temp_dir()}}}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    const std::string gid = parsed["result"].get<std::string>();
    auto stop = call("falcon.stopSeeding", json::array({gid}));
    ASSERT_TRUE(stop.contains("error")) << stop.dump();
    EXPECT_EQ(stop["error"]["code"], 1);
}

// falcon.task.cancel 的 gid 不存在 → code 2（任务未找到）。
TEST_F(JsonRpcCoverageTest, RemoveUnknownGidReturnsNotFound) {
    start_server();
    auto parsed = call("falcon.task.cancel", json::array({"0000000000000def"}));
    ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
    EXPECT_EQ(parsed["error"]["code"], 2);
}

TEST_F(JsonRpcCoverageTest, AddUriReturnsGidAndTellStatusReflectsOptions) {
    start_server();

    const std::string dir = falcon_test_temp_dir();
    json opts = {{"dir", dir}, {"out", "falcon-rpc-cov-out.bin"}};
    auto parsed = call("falcon.task.create",
                       json::array({json::array({"test://local/coverage.bin"}), opts}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    ASSERT_TRUE(parsed["result"].is_string());
    const std::string gid = parsed["result"].get<std::string>();
    EXPECT_EQ(gid.size(), std::size_t{16});

    // addUri 会立即 start_task，StubHandler 瞬时完成（100/100）。
    // 轮询直到任务进入终态，消除与引擎工作线程启动时序的竞态。
    json res;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        auto status = call("falcon.task.get", json::array({gid}));
        ASSERT_TRUE(status.contains("result")) << status.dump();
        res = status["result"];
        const std::string s = res["status"].get<std::string>();
        if (s != "active" && s != "waiting") break;
        ASSERT_LT(std::chrono::steady_clock::now(), deadline)
            << "task did not reach a terminal state: " << status.dump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    EXPECT_EQ(res["gid"], gid);
    EXPECT_EQ(res["status"], "complete");
    EXPECT_EQ(res["files"][0]["path"], dir + "falcon-rpc-cov-out.bin");
    EXPECT_EQ(res["files"][0]["uris"][0]["uri"], "test://local/coverage.bin");
    EXPECT_EQ(res["totalLength"], "100");
    EXPECT_EQ(res["completedLength"], "100");
    EXPECT_EQ(res["downloadSpeed"], "0");
    EXPECT_TRUE(res.contains("errorMessage"));
}

// SNIFF-003: daemon 必须接受 DASH 选轨选项，并在 falcon.task.options 中回显，
// 扩展才能确认 MPD 任务确实按请求选择视频/音频 Representation。
TEST_F(JsonRpcCoverageTest, AddUriAcceptsDashOptionsAndTaskOptionsEchoesThem) {
    start_server();

    const std::string dir = falcon_test_temp_dir();
    json opts = {{"dir", dir},
                 {"out", "falcon-rpc-dash-options.bin"},
                 {"protocol-hint", "dash"},
                 {"dash-video", "worst"},
                 {"dash-audio", "best"}};
    auto created = call("falcon.task.create",
                        json::array({json::array({"test://local/dash-options.bin"}), opts}));
    ASSERT_TRUE(created.contains("result")) << created.dump();
    ASSERT_TRUE(created["result"].is_string());
    const std::string gid = created["result"].get<std::string>();

    auto options = call("falcon.task.options", json::array({gid}));
    ASSERT_TRUE(options.contains("result")) << options.dump();
    EXPECT_EQ(options["result"]["protocol-hint"], "dash");
    EXPECT_EQ(options["result"]["dash-video"], "worst");
    EXPECT_EQ(options["result"]["dash-audio"], "best");
}

// SNIFF-006: 直播录制开关必须能被 daemon 接受并在 falcon.task.options 回显，
// 扩展才能在提交前确认该 HLS 任务已启用停止保存。
TEST_F(JsonRpcCoverageTest, AddUriAcceptsLiveRecordingOptionAndTaskOptionsEchoesIt) {
    start_server();

    const std::string dir = falcon_test_temp_dir();
    json opts = {{"dir", dir},
                 {"out", "falcon-rpc-live-options.bin"},
                 {"protocol-hint", "hls"},
                 {"hls-quality", "worst"},
                 {"live-recording", true}};
    auto created = call("falcon.task.create",
                        json::array({json::array({"test://local/live-options.bin"}), opts}));
    ASSERT_TRUE(created.contains("result")) << created.dump();
    const std::string gid = created["result"].get<std::string>();

    auto options = call("falcon.task.options", json::array({gid}));
    ASSERT_TRUE(options.contains("result")) << options.dump();
    EXPECT_EQ(options["result"]["hls-quality"], "worst");
    EXPECT_EQ(options["result"]["live-recording"], "true");

    json invalid = opts;
    invalid["live-recording"] = "yes";
    auto rejected = call("falcon.task.create",
                         json::array({json::array({"test://local/live-options.bin"}), invalid}));
    ASSERT_TRUE(rejected.contains("error")) << rejected.dump();
    EXPECT_EQ(rejected["error"]["code"], -32602);
}


} // namespace

// falcon.renameTask：参数形状非法 → -32602；gid 不存在 → code 2。
TEST_F(JsonRpcCoverageTest, RenameTaskInvalidParamsAndUnknownGid) {
    start_server();
    for (const auto& params :
         {json::object(), json::array(),
          json::array({"0000000000000abc"}),
          json::array({"0000000000000abc", 42})}) {
        auto parsed = call("falcon.renameTask", params);
        ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
        EXPECT_EQ(parsed["error"]["code"], -32602);
    }
    auto missing =
        call("falcon.renameTask", json::array({"0000000000000abc", "new.bin"}));
    ASSERT_TRUE(missing.contains("error")) << missing.dump();
    EXPECT_EQ(missing["error"]["code"], 2);
}

// falcon.renameTask：非法文件名（空/路径分隔符）→ code 1。
TEST_F(JsonRpcCoverageTest, RenameTaskRejectsInvalidFilename) {
    start_server();
    const std::string dir = falcon_test_temp_dir();
    auto parsed = call("falcon.task.create",
                       json::array({json::array({"test://local/rename-invalid.bin"}),
                                    json{{"dir", dir}, {"out", "falcon-rename-invalid.bin"}}}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    const std::string gid = parsed["result"].get<std::string>();
    const auto task = engine_.get_task(std::stoull(gid, nullptr, 16));
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(5)));
    ASSERT_EQ(task->status(), falcon::TaskStatus::Completed);
    for (const char* bad : {"", "a/b", "a\\b", ".."}) {
        auto renamed = call("falcon.renameTask", json::array({gid, bad}));
        ASSERT_TRUE(renamed.contains("error")) << renamed.dump();
        EXPECT_EQ(renamed["error"]["code"], 1);
    }
}

// falcon.renameTask：完成态任务改名成功——磁盘文件与 tellStatus 路径同步，
// 目标已存在/同名 → code 1 且源文件不动。
TEST_F(JsonRpcCoverageTest, RenameTaskRenamesFileAndUpdatesPaths) {
    start_server();
    const std::string dir = falcon_test_temp_dir();
    const std::string src = dir + "falcon-rename-src.bin";
    const std::string dst = dir + "falcon-rename-dst.bin";

    auto parsed = call("falcon.task.create",
                       json::array({json::array({"test://local/rename-ok.bin"}),
                                    json{{"dir", dir}, {"out", "falcon-rename-src.bin"}}}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    const std::string gid = parsed["result"].get<std::string>();

    // 轮询到终态（StubHandler 瞬时完成，消除引擎线程启动竞态）
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        auto status = call("falcon.task.get", json::array({gid}));
        ASSERT_TRUE(status.contains("result")) << status.dump();
        const std::string s = status["result"]["status"].get<std::string>();
        if (s != "active" && s != "waiting") break;
        ASSERT_LT(std::chrono::steady_clock::now(), deadline)
            << "task did not reach a terminal state: " << status.dump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // stub 不落盘，手工造出成品文件（等价于真实下载产物）
    {
        std::ofstream out(src, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "payload";
    }

    auto renamed = call("falcon.renameTask", json::array({gid, "falcon-rename-dst.bin"}));
    ASSERT_TRUE(renamed.contains("result")) << renamed.dump();
    EXPECT_EQ(renamed["result"].get<std::string>(), gid);

    EXPECT_FALSE(std::filesystem::exists(src));
    ASSERT_TRUE(std::filesystem::exists(dst));
    {
        std::ifstream in(dst, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
        EXPECT_EQ(content, "payload");
    }

    // 引擎内存路径同步 → tellStatus files[0].path 指向新路径
    auto status = call("falcon.task.get", json::array({gid}));
    ASSERT_TRUE(status.contains("result")) << status.dump();
    EXPECT_EQ(status["result"]["files"][0]["path"], dst);

    // 目标已存在（含改回同名）→ code 1，源文件保持不动
    auto again = call("falcon.renameTask", json::array({gid, "falcon-rename-dst.bin"}));
    ASSERT_TRUE(again.contains("error")) << again.dump();
    EXPECT_EQ(again["error"]["code"], 1);
    EXPECT_TRUE(std::filesystem::exists(dst));

    {
        std::ofstream other(dir + "falcon-rename-other.bin", std::ios::binary);
        other << "other";
    }
    auto onto = call("falcon.renameTask", json::array({gid, "falcon-rename-other.bin"}));
    ASSERT_TRUE(onto.contains("error")) << onto.dump();
    EXPECT_EQ(onto["error"]["code"], 1);
    EXPECT_TRUE(std::filesystem::exists(dst));
    EXPECT_TRUE(std::filesystem::exists(dir + "falcon-rename-other.bin"));

    (void)std::filesystem::remove(dst);
    (void)std::filesystem::remove(dir + "falcon-rename-other.bin");
}

// falcon.moveTask：参数形状/-32602、gid 不存在 code 2、空目标目录 code 1。
TEST_F(JsonRpcCoverageTest, MoveTaskInvalidParamsAndUnknownGid) {
    start_server();
    for (const auto& params :
         {json::object(), json::array(),
          json::array({"0000000000000abc"}),
          json::array({"0000000000000abc", 42})}) {
        auto parsed = call("falcon.moveTask", params);
        ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
        EXPECT_EQ(parsed["error"]["code"], -32602);
    }
    auto missing =
        call("falcon.moveTask", json::array({"0000000000000abc", "/tmp"}));
    ASSERT_TRUE(missing.contains("error")) << missing.dump();
    EXPECT_EQ(missing["error"]["code"], 2);
    // 空目标目录：gid 可解析但目标目录非法 → code 1（先于任务查找）
    auto empty_dir =
        call("falcon.moveTask", json::array({"0000000000000abc", ""}));
    ASSERT_TRUE(empty_dir.contains("error")) << empty_dir.dump();
    EXPECT_EQ(empty_dir["error"]["code"], 1);
}

// falcon.moveTask：完成态任务移动成功——目标目录自动创建、磁盘文件与
// tellStatus 路径同步、目标已存在（含移回原地）→ code 1 且文件不动。
TEST_F(JsonRpcCoverageTest, MoveTaskMovesFileAndUpdatesPaths) {
    start_server();
    const std::string dir = falcon_test_temp_dir();
    const std::string src = dir + "falcon-move-src.bin";
    const std::string target_dir = dir + "falcon-move-target";
    const std::string dst =
        (std::filesystem::path(target_dir) / "falcon-move-src.bin").string();

    auto parsed = call("falcon.task.create",
                       json::array({json::array({"test://local/move-ok.bin"}),
                                    json{{"dir", dir}, {"out", "falcon-move-src.bin"}}}));
    ASSERT_TRUE(parsed.contains("result")) << parsed.dump();
    const std::string gid = parsed["result"].get<std::string>();

    // 轮询到终态（StubHandler 瞬时完成，消除引擎线程启动竞态）
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    for (;;) {
        auto status = call("falcon.task.get", json::array({gid}));
        ASSERT_TRUE(status.contains("result")) << status.dump();
        const std::string s = status["result"]["status"].get<std::string>();
        if (s != "active" && s != "waiting") break;
        ASSERT_LT(std::chrono::steady_clock::now(), deadline)
            << "task did not reach a terminal state: " << status.dump();
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }

    // stub 不落盘，手工造出成品文件（等价于真实下载产物）
    {
        std::ofstream out(src, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "payload";
    }

    // 目标目录不存在：移动时自动创建
    auto moved = call("falcon.moveTask", json::array({gid, target_dir}));
    ASSERT_TRUE(moved.contains("result")) << moved.dump();
    EXPECT_EQ(moved["result"].get<std::string>(), gid);

    EXPECT_FALSE(std::filesystem::exists(src));
    ASSERT_TRUE(std::filesystem::exists(dst));
    {
        std::ifstream in(dst, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
        EXPECT_EQ(content, "payload");
    }

    // 引擎内存路径同步 → tellStatus files[0].path 指向新目录
    auto status = call("falcon.task.get", json::array({gid}));
    ASSERT_TRUE(status.contains("result")) << status.dump();
    EXPECT_EQ(status["result"]["files"][0]["path"], dst);

    // 重复移动到同一目标 → code 1（目标同名文件已在），文件保持不动
    auto again = call("falcon.moveTask", json::array({gid, target_dir}));
    ASSERT_TRUE(again.contains("error")) << again.dump();
    EXPECT_EQ(again["error"]["code"], 1);
    EXPECT_TRUE(std::filesystem::exists(dst));
    EXPECT_FALSE(std::filesystem::exists(src));

    // 移回原目录是合法移动（原位置已空）→ 往返成功，路径与磁盘同步还原
    auto back = call("falcon.moveTask", json::array({gid, dir}));
    ASSERT_TRUE(back.contains("result")) << back.dump();
    ASSERT_TRUE(std::filesystem::exists(src));
    EXPECT_FALSE(std::filesystem::exists(dst));
    auto back_status = call("falcon.task.get", json::array({gid}));
    ASSERT_TRUE(back_status.contains("result")) << back_status.dump();
    EXPECT_EQ(back_status["result"]["files"][0]["path"], src);

    // A regular file cannot contain a subdirectory on any platform.
    auto bad_vol = call("falcon.moveTask",
                        json::array({gid, (std::filesystem::path(src) / "child").string()}));
    ASSERT_TRUE(bad_vol.contains("error")) << bad_vol.dump();
    EXPECT_EQ(bad_vol["error"]["code"], 1);
    EXPECT_TRUE(std::filesystem::exists(src));  // 文件不动

    (void)std::filesystem::remove_all(target_dir);
}

// falcon.trash*：未注入回收站 -32603（五方法全量）；注入后参数形状
// -32602、未知 gid/条目 code 2、空回收站 List/Clear 的空形状。
TEST_F(JsonRpcCoverageTest, TrashMethodsUnavailableAndInvalidParams) {
    start_server();
    for (const char* m : {"falcon.trashTask", "falcon.trashList",
                          "falcon.trashRestore", "falcon.trashPurge",
                          "falcon.trashClear"}) {
        auto parsed = call(m, json::array());
        ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
        EXPECT_EQ(parsed["error"]["code"], -32603) << m;
    }

    // 注入后：形状与查找类错误
    const std::string tdir = falcon_test_temp_dir() + "falcon-trash-shape";
    falcon::TrashStore store(tdir);
    server_->set_trash_store(&store);

    for (const auto& params : {json::object(), json::array(),
                               json::array({42}),
                               json::array({"0000000000000abc", "x"})}) {
        auto parsed = call("falcon.trashTask", params);
        ASSERT_TRUE(parsed.contains("error")) << parsed.dump();
        EXPECT_EQ(parsed["error"]["code"], -32602);
    }
    auto missing = call("falcon.trashTask", json::array({"0000000000000abc"}));
    ASSERT_TRUE(missing.contains("error")) << missing.dump();
    EXPECT_EQ(missing["error"]["code"], 2);

    auto empty = call("falcon.trashList", json::array());
    ASSERT_TRUE(empty.contains("result")) << empty.dump();
    EXPECT_TRUE(empty["result"].empty());

    for (const auto& params :
         {json::object(), json::array(), json::array({42})}) {
        auto bad_restore = call("falcon.trashRestore", params);
        ASSERT_TRUE(bad_restore.contains("error")) << bad_restore.dump();
        EXPECT_EQ(bad_restore["error"]["code"], -32602);
        auto bad_purge = call("falcon.trashPurge", params);
        ASSERT_TRUE(bad_purge.contains("error")) << bad_purge.dump();
        EXPECT_EQ(bad_purge["error"]["code"], -32602);
    }
    auto no_entry =
        call("falcon.trashRestore", json::array({"0000000000000abc"}));
    ASSERT_TRUE(no_entry.contains("error")) << no_entry.dump();
    EXPECT_EQ(no_entry["error"]["code"], 2);
    auto no_purge =
        call("falcon.trashPurge", json::array({"0000000000000abc"}));
    ASSERT_TRUE(no_purge.contains("error")) << no_purge.dump();
    EXPECT_EQ(no_purge["error"]["code"], 2);

    auto cleared = call("falcon.trashClear", json::array());
    ASSERT_TRUE(cleared.contains("result")) << cleared.dump();
    EXPECT_EQ(cleared["result"], 0);

    (void)std::filesystem::remove_all(tdir);
}

// falcon.trash* 生命周期：软删除（任务出引擎、成品文件入暂存区、条目
// 记录）→ 还原（文件回原位、条目消失）→ 彻底删除（文件一并清除）→
// 清空（计数返回）。
TEST_F(JsonRpcCoverageTest, TrashTaskLifecycleSoftDeleteRestorePurgeClear) {
    start_server();
    const std::string dir = falcon_test_temp_dir();
    const std::string tdir = dir + "falcon-trash-life";
    falcon::TrashStore store(tdir);
    server_->set_trash_store(&store);

    // StubHandler 瞬时完成：addUri + 轮询到终态（消除引擎线程启动竞态）。
    // lambda 返回非 void：致命断言（ASSERT_*）在此不可用，用 EXPECT + 回退
    auto add_completed = [&](const std::string& out) -> std::string {
        auto parsed = call("falcon.task.create",
                           json::array({json::array({"test://local/" + out}),
                                        json{{"dir", dir}, {"out", out}}}));
        EXPECT_TRUE(parsed.contains("result")) << parsed.dump();
        if (!parsed.contains("result")) return {};
        const std::string gid = parsed["result"].get<std::string>();
        const auto deadline =
            std::chrono::steady_clock::now() + std::chrono::seconds(5);
        for (;;) {
            auto status = call("falcon.task.get", json::array({gid}));
            EXPECT_TRUE(status.contains("result")) << status.dump();
            if (!status.contains("result")) return gid;
            const std::string s =
                status["result"]["status"].get<std::string>();
            if (s != "active" && s != "waiting") break;
            if (std::chrono::steady_clock::now() >= deadline) {
                ADD_FAILURE() << "task did not reach a terminal state: "
                              << status.dump();
                return gid;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return gid;
    };

    const std::string src = dir + "falcon-trash-ok.bin";
    const std::string gid1 = add_completed("falcon-trash-ok.bin");
    {
        std::ofstream out(src, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "payload";
    }

    // 软删除：返回 gid、任务出引擎、文件移入暂存区
    auto trashed = call("falcon.trashTask", json::array({gid1}));
    ASSERT_TRUE(trashed.contains("result")) << trashed.dump();
    EXPECT_EQ(trashed["result"].get<std::string>(), gid1);
    auto gone = call("falcon.task.get", json::array({gid1}));
    ASSERT_TRUE(gone.contains("error")) << gone.dump();

    auto listed = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed.contains("result")) << listed.dump();
    ASSERT_EQ(listed["result"].size(), 1u);
    const auto& entry = listed["result"][0];
    EXPECT_EQ(entry["fileName"], "falcon-trash-ok.bin");
    EXPECT_EQ(entry["status"], "completed");
    EXPECT_EQ(entry["outputPath"], src);
    EXPECT_EQ(entry["fileInTrash"], true);
    EXPECT_EQ(entry["totalBytes"], 100);  // StubHandler total_size=100
    const std::string trash_path = entry["trashFilePath"].get<std::string>();
    EXPECT_FALSE(std::filesystem::exists(src));
    ASSERT_TRUE(std::filesystem::exists(trash_path));

    // 还原：文件回原位、内容保持、暂存文件与条目一并消失
    auto restored = call("falcon.trashRestore", json::array({gid1}));
    ASSERT_TRUE(restored.contains("result")) << restored.dump();
    EXPECT_EQ(restored["result"].get<std::string>(), src);
    ASSERT_TRUE(std::filesystem::exists(src));
    EXPECT_FALSE(std::filesystem::exists(trash_path));
    {
        std::ifstream in(src, std::ios::binary);
        std::string content((std::istreambuf_iterator<char>(in)),
                            std::istreambuf_iterator<char>());
        EXPECT_EQ(content, "payload");
    }
    auto empty_after = call("falcon.trashList", json::array());
    ASSERT_TRUE(empty_after.contains("result")) << empty_after.dump();
    EXPECT_EQ(empty_after["result"].size(), 0u);

    // 还原后再删同一 gid → 任务已不在引擎，code 2
    auto re_trash = call("falcon.trashTask", json::array({gid1}));
    ASSERT_TRUE(re_trash.contains("error")) << re_trash.dump();
    EXPECT_EQ(re_trash["error"]["code"], 2);

    // 无成品文件的任务软删除：只记录不移动（fileInTrash false）
    const std::string gid2 = add_completed("falcon-trash-nofile.bin");
    // The session-native stub now writes a real 100-byte payload for tasks
    // with an explicit output path; remove it to model "no finished file".
    (void)std::filesystem::remove(dir + "falcon-trash-nofile.bin");
    auto trashed2 = call("falcon.trashTask", json::array({gid2}));
    ASSERT_TRUE(trashed2.contains("result")) << trashed2.dump();
    auto listed2 = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed2.contains("result")) << listed2.dump();
    ASSERT_EQ(listed2["result"].size(), 1u);
    EXPECT_EQ(listed2["result"][0]["status"], "completed");
    EXPECT_EQ(listed2["result"][0]["fileInTrash"], false);
    EXPECT_TRUE(
        listed2["result"][0]["trashFilePath"].get<std::string>().empty());

    // 彻底删除（条目存在但无文件）：条目清除，再次 purge code 2
    auto purged = call("falcon.trashPurge", json::array({gid2}));
    ASSERT_TRUE(purged.contains("result")) << purged.dump();
    EXPECT_EQ(purged["result"], true);
    auto listed3 = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed3.contains("result")) << listed3.dump();
    EXPECT_EQ(listed3["result"].size(), 0u);
    auto re_purge = call("falcon.trashPurge", json::array({gid2}));
    ASSERT_TRUE(re_purge.contains("error")) << re_purge.dump();
    EXPECT_EQ(re_purge["error"]["code"], 2);

    // 带文件的彻底删除：磁盘暂存文件一并消失
    const std::string src3 = dir + "falcon-trash-purge.bin";
    const std::string gid3 = add_completed("falcon-trash-purge.bin");
    {
        std::ofstream out(src3, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "gone";
    }
    auto trashed3 = call("falcon.trashTask", json::array({gid3}));
    ASSERT_TRUE(trashed3.contains("result")) << trashed3.dump();
    auto listed4 = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed4.contains("result")) << listed4.dump();
    ASSERT_EQ(listed4["result"].size(), 1u);
    const std::string trash_path3 =
        listed4["result"][0]["trashFilePath"].get<std::string>();
    ASSERT_TRUE(std::filesystem::exists(trash_path3));
    auto purged3 = call("falcon.trashPurge", json::array({gid3}));
    ASSERT_TRUE(purged3.contains("result")) << purged3.dump();
    EXPECT_FALSE(std::filesystem::exists(trash_path3));

    // 清空：两个条目一并清除，计数准确；空仓再清返回 0
    const std::string src4 = dir + "falcon-trash-clear-a.bin";
    const std::string src5 = dir + "falcon-trash-clear-b.bin";
    const std::string gid4 = add_completed("falcon-trash-clear-a.bin");
    const std::string gid5 = add_completed("falcon-trash-clear-b.bin");
    for (const auto* p : {src4.c_str(), src5.c_str()}) {
        std::ofstream out(p, std::ios::binary);
        ASSERT_TRUE(out.is_open());
        out << "x";
    }
    ASSERT_TRUE(call("falcon.trashTask", json::array({gid4})).contains("result"));
    ASSERT_TRUE(call("falcon.trashTask", json::array({gid5})).contains("result"));
    auto cleared = call("falcon.trashClear", json::array());
    ASSERT_TRUE(cleared.contains("result")) << cleared.dump();
    EXPECT_EQ(cleared["result"], 2);
    auto listed5 = call("falcon.trashList", json::array());
    ASSERT_TRUE(listed5.contains("result")) << listed5.dump();
    EXPECT_EQ(listed5["result"].size(), 0u);
    auto empty_clear = call("falcon.trashClear", json::array());
    ASSERT_TRUE(empty_clear.contains("result")) << empty_clear.dump();
    EXPECT_EQ(empty_clear["result"], 0);

    (void)std::filesystem::remove_all(tdir);
    (void)std::filesystem::remove(src);
    (void)std::filesystem::remove(src3);
    (void)std::filesystem::remove(src4);
    (void)std::filesystem::remove(src5);
}
