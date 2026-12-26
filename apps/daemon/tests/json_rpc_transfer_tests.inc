// ---- 设备传送（todo DDC-005b）：falcon.transfer* 三方法 ----------------

namespace {

/// 轮询等待传送行落到终态（worker 异步推进；20ms 步进 + 总超时）
bool wait_transfer_terminal(falcon::daemon::rpc::TransferService& svc,
                            const std::string& id, std::string& status_out,
                            int timeout_ms = 10000) {
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeout_ms);
    while (std::chrono::steady_clock::now() < deadline) {
        falcon::daemon::rpc::TransferRecord r;
        if (svc.record_snapshot(id, r) && r.status != "queued" &&
            r.status != "sending") {
            status_out = r.status;
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

/// 随机内容文件（确定性 mt19937，回归可复现）
std::filesystem::path make_random_file(const std::filesystem::path& dir,
                                       const std::string& name,
                                       std::size_t size) {
    std::filesystem::create_directories(dir);
    std::mt19937 rng(12345 + static_cast<unsigned>(size));
    std::vector<char> data(size);
    for (auto& b : data) {
        b = static_cast<char>(rng() & 0xff);
    }
    const auto path = dir / name;
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    return path;
}

std::string file_sha256(const std::filesystem::path& path) {
    return falcon::FileHasher::calculate_streaming(
        path.generic_string(), falcon::HashAlgorithm::SHA256);
}

/// 一对服务的回环装配：两服务 + 回环 transport 互投（测试各用例复用）
struct TransferLoopbackPair {
    falcon::daemon::rpc::TransferTransport ta;
    falcon::daemon::rpc::TransferTransport tb;
    falcon::daemon::rpc::TransferService sender;
    falcon::daemon::rpc::TransferService receiver;

    TransferLoopbackPair(
        falcon::daemon::rpc::TransferService::Config scfg,
        falcon::daemon::rpc::TransferService::Config rcfg)
        : sender(scfg), receiver(rcfg) {
        falcon::daemon::rpc::wire_loopback_transport(ta, tb);
        // 回环方向：sender 经 ta.send 出帧 → wire_loopback 落到 tb.deliver
        // → 必须投给 receiver；receiver 回帧经 tb.send → ta.deliver → sender
        ta.deliver = [this](const std::vector<uint8_t>& f) {
            sender.enqueue_inbound(f);
        };
        tb.deliver = [this](const std::vector<uint8_t>& f) {
            receiver.enqueue_inbound(f);
        };
        sender.bind_transport(&ta);
        receiver.bind_transport(&tb);
    }
};

} // namespace

/// 真实回环端到端（设计 §7 验收 1/2/5 形状，daemon 侧引擎）：多 CHUNK
/// 停等重装 + SHA-256 终验 + 原子改名 + 空文件往返，字节级相等。
TEST(JsonRpcServerTransferTest, TransferLoopbackEndsToEnd) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto big = make_random_file(tmp / "src", "报告 final v2.bin",
                                      1536 * 1024);  // 多 CHUNK + UTF-8 空格名
    const std::string expect_sha = file_sha256(big);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 64 * 1024;
    rcfg.max_frame_bytes = 128 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);

    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({"peer-b", big.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];
    EXPECT_EQ(submitted["direction"], "send");

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id, status));
    EXPECT_EQ(status, "done");
    falcon::daemon::rpc::TransferRecord send_row;
    ASSERT_TRUE(pair.sender.record_snapshot(id, send_row));
    EXPECT_EQ(send_row.transferred, send_row.size);
    EXPECT_EQ(send_row.sha256, expect_sha);

    // 接收侧同一 id 对账 + 台账同形状（界面同一数据源）
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(pair.receiver.record_snapshot(id, recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");
    EXPECT_EQ(recv_row.transferred, recv_row.size);

    // 字节级相等 + 终验哈希 + .part 无残留
    const auto dest = recv_dir / "报告 final v2.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    {
        // 流必须在本作用域内关掉：Windows 上未关闭的 ifstream 会锁住文件，
        // 后面 remove_all(tmp) 会抛 "being used by another process"
        std::ifstream a(big, std::ios::binary), b(dest, std::ios::binary);
        ASSERT_TRUE(a && b);
        EXPECT_EQ(std::string(std::istreambuf_iterator<char>(a),
                              std::istreambuf_iterator<char>()),
                  std::string(std::istreambuf_iterator<char>(b),
                              std::istreambuf_iterator<char>()));
    }
    int entries = 0;
    for (const auto& e : std::filesystem::directory_iterator(recv_dir)) {
        (void)e;
        ++entries;
    }
    EXPECT_EQ(entries, 1);  // 只有成品，无 .part

    // 空文件往返（验收 5）：OFFER → ACCEPT → 无 CHUNK → DONE → RESULT
    const auto empty = make_random_file(tmp / "src", "empty.bin", 0);
    json submitted2 = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({"peer-b", empty.generic_string()})));
    ASSERT_TRUE(submitted2.contains("id"));
    std::string status2;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, submitted2["id"], status2));
    EXPECT_EQ(status2, "done");
    EXPECT_TRUE(std::filesystem::exists(recv_dir / "empty.bin"));

    // 收尾不清错：残留文件被占用时不能让用例以未捕获异常收场
    std::error_code cleanup_ec;
    std::filesystem::remove_all(tmp, cleanup_ec);
}

/// 提交期帧预算门 + 投递失败立即收口（DDC-005b "OFFER stall" 回归）：
/// 超预算的 chunk 必须在 submit 阶段被拒，而不是把帧发出去等看门狗；
/// 传输缝回 false 时对应传送必须立即 failed，不留 "sending" 行。
TEST(JsonRpcServerTransferTest, SubmitRejectsChunkAboveFrameBudget) {
    const auto tmp = std::filesystem::temp_directory_path() /
                     ("falcon-xfer-budget-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto src = make_random_file(tmp / "src", "budget.bin", 4096);

    falcon::daemon::rpc::TransferService::Config cfg;
    cfg.chunk_size = 64 * 1024;  // 64 KiB 载荷塞不进默认 65507 字节帧预算
    falcon::daemon::rpc::TransferService svc(cfg);
    // 先满足「传输已绑定」前置条件，才能落到帧预算门
    falcon::daemon::rpc::TransferTransport bound;
    bound.send = [](const std::vector<uint8_t>&) { return true; };
    bound.deliver = [](const std::vector<uint8_t>&) {};
    svc.bind_transport(&bound);

    json submitted = rpc_outcome_json(svc.submit_transfer(
        json::array({"peer-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("error")) << submitted.dump();
    EXPECT_EQ(submitted["error"]["code"], -32000);
    EXPECT_NE(std::string(submitted["error"]["message"])
                  .find("frame budget"),
              std::string::npos)
        << submitted["error"]["message"].dump();
    // 被拒的提交不入册
    EXPECT_FALSE(submitted.contains("id"));

    std::filesystem::remove_all(tmp);
}

TEST(JsonRpcServerTransferTest, TransportRefusalFailsTransferImmediately) {
    const auto tmp = std::filesystem::temp_directory_path() /
                     ("falcon-xfer-refuse-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto src = make_random_file(tmp / "src", "refuse.bin", 4096);

    falcon::daemon::rpc::TransferService::Config cfg;
    cfg.watchdog_seconds = 30;  // 必须靠投递回执收口，而不是等超时
    falcon::daemon::rpc::TransferService svc(cfg);

    // 缝回 false = 帧没有真的出去（通道断/超出数据报上限）
    falcon::daemon::rpc::TransferTransport dead;
    dead.send = [](const std::vector<uint8_t>&) { return false; };
    dead.deliver = [](const std::vector<uint8_t>&) {};
    svc.bind_transport(&dead);

    json submitted = rpc_outcome_json(svc.submit_transfer(
        json::array({"peer-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(svc, id, status, 5000))
        << "transfer must settle without waiting out the 30s watchdog";
    EXPECT_EQ(status, "failed");
    falcon::daemon::rpc::TransferRecord row;
    ASSERT_TRUE(svc.record_snapshot(id, row));
    EXPECT_EQ(row.reason, "send failed");

    std::filesystem::remove_all(tmp);
}

/// 拒绝/超时/取消路径（验收 4 + 看门狗 §6）：终验名已存在 → refused
/// exists；发送侧尺寸门 → failed size；黑洞传输等帧 → timeout；用户
/// 取消 → canceled；接收侧坏名 → REFUSE name 且不入册。
TEST(JsonRpcServerTransferTest, TransferRefuseTimeoutCancelPaths) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-bad-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.save_dir = recv_dir.generic_string();

    // ① 终名已存在 → REFUSE exists → 发送侧 refused
    const auto src1 = make_random_file(tmp / "src", "dup.bin", 16 * 1024);
    std::filesystem::create_directories(recv_dir);
    { std::ofstream touch(recv_dir / "dup.bin", std::ios::binary); }
    {
        TransferLoopbackPair pair(scfg, rcfg);
        json s = rpc_outcome_json(pair.sender.submit_transfer(
            json::array({"peer-b", src1.generic_string()})));
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(pair.sender, s["id"], st));
        EXPECT_EQ(st, "refused");
        falcon::daemon::rpc::TransferRecord r;
        ASSERT_TRUE(pair.sender.record_snapshot(s["id"], r));
        EXPECT_EQ(r.reason, "exists");
        // 接收侧被拒 OFFER 不入册
        EXPECT_TRUE(pair.receiver.records_snapshot().empty());
    }

    // ② 发送侧尺寸门（worker 上限 1 KiB，文件 16 KiB）→ failed size，
    //    帧不出门（黑洞对端收不到任何帧）
    const auto src2 = make_random_file(tmp / "src", "big.bin", 16 * 1024);
    {
        falcon::daemon::rpc::TransferService::Config tiny = scfg;
        tiny.max_file_size = 1024;
        falcon::daemon::rpc::TransferTransport blackhole;
        blackhole.send = [](const std::vector<uint8_t>&) { return true; };
        falcon::daemon::rpc::TransferService solo(tiny);
        solo.bind_transport(&blackhole);
        json s = rpc_outcome_json(solo.submit_transfer(json::array({"peer-b", src2.generic_string()})));
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(solo, s["id"], st));
        EXPECT_EQ(st, "failed");
        falcon::daemon::rpc::TransferRecord r;
        ASSERT_TRUE(solo.record_snapshot(s["id"], r));
        EXPECT_EQ(r.reason, "size");
    }

    // ③ 黑洞传输等帧超时 → failed timeout（watchdog 1s）
    {
        falcon::daemon::rpc::TransferService::Config slow = scfg;
        slow.watchdog_seconds = 1;
        falcon::daemon::rpc::TransferTransport blackhole;
        blackhole.send = [](const std::vector<uint8_t>&) { return true; };
        falcon::daemon::rpc::TransferService solo(slow);
        solo.bind_transport(&blackhole);
        json s = rpc_outcome_json(solo.submit_transfer(json::array({"peer-b", src2.generic_string()})));
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(solo, s["id"], st, 5000));
        EXPECT_EQ(st, "failed");
        falcon::daemon::rpc::TransferRecord r;
        ASSERT_TRUE(solo.record_snapshot(s["id"], r));
        EXPECT_EQ(r.reason, "timeout");
    }

    // ④ 用户取消（黑洞传输在途取消）→ canceled
    {
        falcon::daemon::rpc::TransferTransport blackhole;
        blackhole.send = [](const std::vector<uint8_t>&) { return true; };
        falcon::daemon::rpc::TransferService solo(scfg);
        solo.bind_transport(&blackhole);
        json s = rpc_outcome_json(solo.submit_transfer(json::array({"peer-b", src2.generic_string()})));
        const std::string id = s["id"];
        json c = rpc_outcome_json(solo.cancel_transfer(json::array({id})));
        ASSERT_TRUE(c.contains("id")) << c.dump();
        std::string st;
        ASSERT_TRUE(wait_transfer_terminal(solo, id, st));
        EXPECT_EQ(st, "canceled");
        // 终态行再取消 → -32000
        json again = rpc_outcome_json(solo.cancel_transfer(json::array({id})));
        ASSERT_TRUE(again.contains("error"));
        EXPECT_EQ(again["error"]["code"], -32000);
    }

    // ⑤ 接收侧坏名（../ 路径分隔）→ REFUSE reason=name 且不入册
    {
        TransferLoopbackPair pair(scfg, rcfg);
        // 手工构造 OFFER 帧（绕过发送侧的文件名门，直测接收侧净化）
        std::vector<uint8_t> frame = falcon::daemon::rpc::make_transfer_frame(
            0x01, json{{"id", "xfer-evil"}, {"name", "../evil.bin"},
                       {"size", 8}, {"sha256", std::string(64, 'a')},
                       {"chunk", 65536}});
        std::vector<std::vector<uint8_t>> replies;
        pair.tb.send = [&](const std::vector<uint8_t>& f) {
            replies.push_back(f);  // 捕获接收侧回帧
            return true;
        };
        pair.receiver.enqueue_inbound(frame);
        for (int i = 0; i < 50 && replies.empty(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        ASSERT_EQ(replies.size(), 1u);
        std::uint8_t type = 0;
        json body;
        std::vector<uint8_t> payload;
        ASSERT_TRUE(falcon::daemon::rpc::parse_transfer_frame(
            replies[0], type, body, payload));
        EXPECT_EQ(type, 0x03);  // REFUSE
        EXPECT_EQ(body["reason"], "name");
        EXPECT_TRUE(pair.receiver.records_snapshot().empty());
    }

    std::filesystem::remove_all(tmp);
}

/// RPC 面回环：HTTP 提交 → 状态查询轮询到 done → 成品字节一致；错误面
/// （未绑定传输缝 / 非常规文件 / 坏参数 / 未知 id 取消与查询）；
/// listMethods 含三方法。
TEST(JsonRpcServerTransferTest, TransferRpcLoopbackSubmitStatusCancel) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-rpc-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "rpc.bin", 300 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);

    // daemon 侧服务 = 发送端；对端接收服务在测试体，回环 transport 互投
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferService daemon_side(scfg);
    falcon::daemon::rpc::TransferService peer_side(rcfg);
    falcon::daemon::rpc::TransferTransport ta, tb;
    falcon::daemon::rpc::wire_loopback_transport(ta, tb);
    // daemon 侧 = 发送端：ta.send 出帧 → tb.deliver → 对端接收服务；
    // 对端回帧 → ta.deliver → daemon 侧
    ta.deliver = [&daemon_side](const std::vector<uint8_t>& f) {
        daemon_side.enqueue_inbound(f);
    };
    tb.deliver = [&peer_side](const std::vector<uint8_t>& f) {
        peer_side.enqueue_inbound(f);
    };
    daemon_side.bind_transport(&ta);
    peer_side.bind_transport(&tb);
    server.set_transfer_service(&daemon_side);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 提交（params[0]=对端 id、params[1]=本地路径）→ id
    json submitted = call("falcon.transferSubmit",
                          json::array({"peer-x", src.generic_string()}));
    ASSERT_TRUE(submitted.contains("result")) << submitted.dump();
    const std::string id = submitted["result"]["id"];
    EXPECT_EQ(submitted["result"]["direction"], "send");

    // 状态查询轮询到终态（worker 异步推进）
    std::string final_status;
    for (int i = 0; i < 500; ++i) {
        json st = call("falcon.transferStatus", json::array({id}));
        ASSERT_TRUE(st.contains("result")) << st.dump();
        const auto& rows = st["result"]["transfers"];
        ASSERT_EQ(rows.size(), 1u);
        const std::string s = rows[0]["status"];
        if (s != "queued" && s != "sending") {
            final_status = s;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_EQ(final_status, "done");

    // 汇总面 + 成品字节一致 + 接收侧台账
    json st = call("falcon.transferStatus", json::array());
    ASSERT_TRUE(st.contains("result"));
    EXPECT_EQ(st["result"]["summary"]["done"], 1);
    const auto dest = recv_dir / "rpc.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(peer_side.record_snapshot(id, recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");

    // 错误面：未知 id 查询与取消 → -32000；目录（非常规文件）→ -32000；
    // 坏参数形状 → -32602
    json unknown = call("falcon.transferStatus", json::array({"no-such"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    unknown = call("falcon.transferCancel", json::array({"no-such"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    json notfile = call("falcon.transferSubmit",
                        json::array({"peer-x", (tmp / "src").generic_string()}));
    ASSERT_TRUE(notfile.contains("error"));
    EXPECT_EQ(notfile["error"]["code"], -32000);
    json bad = call("falcon.transferSubmit", json::array({"peer-x"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);

    // 未绑定传输缝的独立服务：submit 报 -32000（设备通道未接线前的诚实面）
    {
        falcon::daemon::rpc::TransferService unbound;
        json err = rpc_outcome_json(unbound.submit_transfer(
            json::array({"peer-x", src.generic_string()})));
        ASSERT_TRUE(err.contains("error"));
        EXPECT_EQ(err["error"]["code"], -32000);
    }

    // listMethods：falcon.transfer* 恰四个（transferFrame = 临时帧泵面）
    json lm = call("system.listMethods", json::array());
    ASSERT_TRUE(lm.contains("result"));
    int transfer_methods = 0;
    for (const auto& m : lm["result"]) {
        const std::string name = m.get<std::string>();
        if (name.rfind("falcon.transfer", 0) == 0) ++transfer_methods;
    }
    EXPECT_EQ(transfer_methods, 4);

    std::filesystem::remove_all(tmp);
}


// ---- UI-D2D-001：RPC 帧泵传输面（falcon.transferFrame + 路由 + 探针） ----

#include "rpc/rpc_transfer_transport.hpp"

namespace {

/// 测试文件临时根（一用例一 tag；pid 兜底防串扰）
std::filesystem::path d2d_tmp_dir(const char* tag) {
    return std::filesystem::temp_directory_path()
           / ("falcon-d2d-" + std::string(tag) + "-"
              + std::to_string(getpid()));
}

/// 帧泵缝类型（可读别名）
using PostFrameFn = std::function<falcon::daemon::rpc::RpcDispatchOutcome(
    const std::string& endpoint, const std::string& frame_hex,
    const std::string& self_endpoint)>;

/// 单个 transport 的最小 Deps（各用例按需覆盖字段）
falcon::daemon::rpc::RpcTransferTransport::Deps base_deps(
    const std::string& self, PostFrameFn post) {
    falcon::daemon::rpc::RpcTransferTransport::Deps deps;
    deps.self_endpoint = self;
    deps.post_frame = std::move(post);
    return deps;
}

} // namespace

/// 路由登记（UI-D2D-001 核心机制）：submit observer 登记 transfer id →
/// 对端台账 endpoint（出站寻址源）；accept_inbound 登记发送侧自报基址
///（回帧寻址源）；无路由的出站帧丢弃；形状非法的入站帧拒收。
TEST(RpcTransferTransportTest, RoutesSubmitInboundAndDropsUnrouted) {
    std::vector<std::string> posted_to;
    std::vector<std::string> posted_self;

    falcon::daemon::rpc::RpcTransferTransport::Deps deps =
        base_deps("a-base", [&](const std::string& endpoint,
                                const std::string& frame_hex,
                                const std::string& self) {
            (void)frame_hex;
            posted_to.push_back(endpoint);
            posted_self.push_back(self);
            return nlohmann::json{{"accepted", true}};
        });
    deps.resolve_endpoint = [](const std::string& device_id) {
        return device_id == "dev-b" ? std::string("10.0.0.9:6800")
                                    : std::string{};
    };
    std::vector<std::vector<uint8_t>> sunk;
    deps.inbound_sink = [&](const std::vector<uint8_t>& f) {
        sunk.push_back(f);
    };
    falcon::daemon::rpc::RpcTransferTransport rt(deps);

    // submit observer：dev-b 有台账基址 → 路由登记；未知设备 → 空路由
    rt.observe_submit("t1", "dev-b");
    rt.observe_submit("t2", "dev-unknown");
    EXPECT_TRUE(rt.has_route("t1"));
    EXPECT_TRUE(rt.has_route("t2"));  // 登记了（空串），出站时按空丢弃
    EXPECT_FALSE(rt.has_route("t9"));

    // 出站：t1 有非空路由 → 帧泵收到对端基址 + 本端自报基址
    std::vector<uint8_t> offer = falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t1"}, {"name", "a.bin"}, {"size", 1},
                   {"sha256", std::string(64, 'a')}, {"chunk", 65536}});
    rt.transport().send(offer);
    ASSERT_EQ(posted_to.size(), 1u);
    EXPECT_EQ(posted_to[0], "10.0.0.9:6800");
    EXPECT_EQ(posted_self[0], "a-base");

    // 出站：t9 无路由 → 丢弃（看门狗按等帧超时收口，不猜地址）
    std::vector<uint8_t> orphan = falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t9"}, {"name", "x.bin"}, {"size", 1},
                   {"sha256", std::string(64, 'b')}, {"chunk", 65536}});
    rt.transport().send(orphan);
    EXPECT_EQ(posted_to.size(), 1u);

    // 入站：发送侧自报基址登记回帧路由 + 帧投入站汇
    std::vector<uint8_t> accept = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t3"}});
    EXPECT_TRUE(rt.accept_inbound("10.0.0.7:6800", accept));
    ASSERT_EQ(sunk.size(), 1u);
    EXPECT_EQ(sunk[0], accept);
    ASSERT_TRUE(rt.has_route("t3"));
    // 回帧走入站登记的路由
    rt.transport().send(accept);
    ASSERT_EQ(posted_to.size(), 2u);
    EXPECT_EQ(posted_to[1], "10.0.0.7:6800");

    // 入站形状非法（坏头）→ 拒收不投汇
    EXPECT_FALSE(rt.accept_inbound("10.0.0.7:6800", {0x00, 0x01}));
    EXPECT_EQ(sunk.size(), 1u);
}

/// 帧泵回环全链（协议面复用 DDC-005b 停等引擎）：两 TransferService +
/// 两 RpcTransferTransport 互为对端（假泵直投对端 accept_inbound），
/// 多 CHUNK 文件字节级往返。出站路由两条登记路径都真实参与：发送侧
/// submit observer（台账基址）+ 接收侧入站自报基址（回帧寻址）。
TEST(RpcTransferTransportTest, FramePumpLoopbackTransfersFile) {
    const auto tmp = d2d_tmp_dir("pump");
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "pump.bin", 700 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 64 * 1024;
    rcfg.max_frame_bytes = 128 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferService sender(scfg);
    falcon::daemon::rpc::TransferService receiver(rcfg);

    // 互相直投的对端指针（两 transport 循环引用；submit 前已就位）
    falcon::daemon::rpc::RpcTransferTransport* peer_a = nullptr;
    falcon::daemon::rpc::RpcTransferTransport* peer_b = nullptr;
    // A（发送侧）：出站路由来自 submit observer；假泵把 hex 帧投到 B
    // 入站（自报 a-base，B 据此登记回帧路由）。B 的回帧全部走 A 站
    // 入站登记的路由，本侧出站只会在 submit 时打台账学到的对端基址
    falcon::daemon::rpc::RpcTransferTransport::Deps da = base_deps(
        "a-base", [&peer_b](const std::string& endpoint,
                            const std::string& frame_hex,
                            const std::string& self) {
            EXPECT_EQ(endpoint, "b-base");
            EXPECT_EQ(self, "a-base");
            EXPECT_NE(peer_b, nullptr);
            if (peer_b) {
                EXPECT_TRUE(peer_b->accept_inbound(
                    self, hex_to_frame_bytes(frame_hex)));
            }
            return nlohmann::json{{"accepted", true}};
        });
    // 台账基址与对端自报基址是同一地址（生产同形）：两路路由登记
    // 同源，OFFER 出站打 b-base、回帧后路由仍为 b-base
    da.resolve_endpoint = [](const std::string& id) {
        return id == "dev-b" ? std::string("b-base") : std::string{};
    };
    da.inbound_sink = [&sender](const std::vector<uint8_t>& f) {
        // A 入站 = B 的回帧（ACCEPT/ACK/RESULT）→ 发送侧服务
        sender.enqueue_inbound(f);
    };
    falcon::daemon::rpc::RpcTransferTransport ra(std::move(da));
    // B（接收侧）：台账不可知（接收侧回帧路由 = 入站自报基址）；假泵
    // 把回帧投到 A 入站（自报 b-base）
    falcon::daemon::rpc::RpcTransferTransport::Deps db = base_deps(
        "b-base", [&peer_a](const std::string& endpoint,
                            const std::string& frame_hex,
                            const std::string& self) {
            EXPECT_EQ(endpoint, "a-base");
            EXPECT_EQ(self, "b-base");
            EXPECT_NE(peer_a, nullptr);
            if (peer_a) {
                EXPECT_TRUE(peer_a->accept_inbound(
                    self, hex_to_frame_bytes(frame_hex)));
            }
            return nlohmann::json{{"accepted", true}};
        });
    db.inbound_sink = [&receiver](const std::vector<uint8_t>& f) {
        // B 入站 = A 的出站帧（OFFER/CHUNK/DONE）→ 接收侧服务
        receiver.enqueue_inbound(f);
    };
    falcon::daemon::rpc::RpcTransferTransport rb(std::move(db));
    peer_a = &ra;
    peer_b = &rb;

    sender.bind_transport(&ra.transport());
    sender.set_submit_observer([&ra](const std::string& id,
                                     const std::string& device) {
        ra.observe_submit(id, device);
    });
    receiver.bind_transport(&rb.transport());

    json submitted = rpc_outcome_json(sender.submit_transfer(
        json::array({"dev-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(sender, submitted["id"], status));
    EXPECT_EQ(status, "done");

    const auto dest = recv_dir / "pump.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(receiver.record_snapshot(submitted["id"], recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");

    std::filesystem::remove_all(tmp);
}

/// falcon.transferFrame 分派面：未注入帧泵 -32603；坏 hex（奇数长/非
/// hex 位/空帧/坏头）-32602；合法帧 accepted + 投入站汇 + 自报基址
/// 登记；secret 配置时走既有 token 闸（-32001）——pairExchange 的豁免
/// 不覆盖本方法（临时传输面的鉴权边界，header 注记）。
TEST(JsonRpcServerTransferTest, TransferFrameDispatchAndTokenGate) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 未注入帧泵：-32603（与 browse/pair/connection 族同语义）
    json resp = call("falcon.transferFrame", json::array({"00"}));
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], -32603);

    std::vector<std::vector<uint8_t>> sunk;
    falcon::daemon::rpc::RpcTransferTransport::Deps deps = base_deps(
        "self-base", [](const std::string&, const std::string&,
                        const std::string&) {
            return nlohmann::json{{"accepted", true}};
        });
    deps.inbound_sink = [&](const std::vector<uint8_t>& f) {
        sunk.push_back(f);
    };
    falcon::daemon::rpc::RpcTransferTransport rt(std::move(deps));
    server.set_transfer_transport(&rt);

    // 坏 hex：奇数长度 / 非 hex 位 / 空帧 / 缺参
    resp = call("falcon.transferFrame", json::array({"abc"}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    resp = call("falcon.transferFrame", json::array({"zz"}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    resp = call("falcon.transferFrame", json::array({""}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    resp = call("falcon.transferFrame", json::array());
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);

    // 合法帧（类型字节任意——形状门在分派层，协议语义在引擎）：
    // accepted true + 投入站汇 + 自报基址登记为回帧路由
    std::vector<uint8_t> frame = falcon::daemon::rpc::make_transfer_frame(
        0x02, json{{"id", "t-frame"}});
    const std::string hex = frames_to_hex(frame);
    resp = call("falcon.transferFrame",
                json::array({hex, "10.0.0.5:6800"}));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["accepted"], true);
    ASSERT_EQ(sunk.size(), 1u);
    EXPECT_EQ(sunk[0], frame);
    EXPECT_TRUE(rt.has_route("t-frame"));

    // 形状非法的载荷（头部长度超出实际）→ -32602
    resp = call("falcon.transferFrame", json::array({"0001020304"}));
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32602);
    EXPECT_EQ(sunk.size(), 1u);

    // token 闸：无 token 直打 → -32001
    json gated = jsonrpc_call("127.0.0.1", server.port(),
                              {{"jsonrpc", "2.0"}, {"id", 2},
                               {"method", "falcon.transferFrame"},
                               {"params", json::array({hex})}});
    ASSERT_TRUE(gated.contains("error"));
    EXPECT_EQ(gated["error"]["code"], -32001);
    EXPECT_EQ(sunk.size(), 1u);
}
