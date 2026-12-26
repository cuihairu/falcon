// ---- DDC-008a 入站授权门：接收侧处理 OFFER 前按发送方设备 id 查表 ----

namespace {

/// DDC-008a 用合法 64-hex 设备 id（DevicePermissionStore::grant 要求形状）
std::string device_id_from_seed(const std::string& seed) {
    static const char* hexdigits = "0123456789abcdef";
    std::string id(64, '0');
    for (std::size_t i = 0; i < id.size(); ++i) {
        id[i] = hexdigits[(static_cast<unsigned char>(seed[i % seed.size()]) +
                           i) % 16];
    }
    return id;
}

} // namespace

/// 授权门未放行（default-deny）：OFFER 在落账/落盘之前被拒，发送方收
/// REFUSE(unauthorized)，接收侧零台账、目录都不创建（撤权后的形状同此）
TEST(JsonRpcServerTransferTest, InboundAuthorizerDeniesUngrantedSender) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "denied.bin", 64 * 1024);

    falcon::daemon::rpc::ConnectsPermissionStore grants;  // 空表 = 全部默认拒绝
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 16 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 16 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);
    pair.receiver.set_inbound_authorizer(
        [&grants](const std::string& peer) {
            return grants.check(peer,
                                falcon::net::DeviceCapability::kFileTransfer);
        });

    const std::string peer = device_id_from_seed("dev-a");
    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id, status));
    EXPECT_EQ(status, "refused");
    falcon::daemon::rpc::TransferRecord send_row;
    ASSERT_TRUE(pair.sender.record_snapshot(id, send_row));
    EXPECT_EQ(send_row.reason, "unauthorized");

    // 接收侧：无台账行、无落盘目录（先于校验/落账/落盘的证明）
    falcon::daemon::rpc::TransferRecord recv_row;
    EXPECT_FALSE(pair.receiver.record_snapshot(id, recv_row));
    EXPECT_FALSE(std::filesystem::exists(recv_dir));
    std::filesystem::remove_all(tmp);
}

/// 授权门放行：获准设备的传送照常走完（字节级一致 + SHA 终验），
/// 接收台账 from 记账（发送方自报，DDC-002b 前的过渡形态）
TEST(JsonRpcServerTransferTest, InboundAuthorizerAllowsGrantedSender) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-ok-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "granted.bin", 200 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::daemon::rpc::ConnectsPermissionStore grants;
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 32 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 32 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);
    pair.receiver.set_inbound_authorizer(
        [&grants](const std::string& peer) {
            return grants.check(peer,
                                falcon::net::DeviceCapability::kFileTransfer);
        });

    const std::string peer = device_id_from_seed("dev-a");
    grants.grant(peer, falcon::net::DeviceCapability::kFileTransfer, "tester");

    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    const std::string id = submitted["id"];

    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id, status));
    EXPECT_EQ(status, "done");

    const auto dest = recv_dir / "granted.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(pair.receiver.record_snapshot(id, recv_row));
    EXPECT_EQ(recv_row.status, "done");
    EXPECT_EQ(recv_row.device_id, peer);
    std::filesystem::remove_all(tmp);
}

/// 撤权即刻生效：先传成功，revoke 后的新请求被拒（reason=unauthorized，
/// 非 exists——门先于一切校验），早前成品不受影响
TEST(JsonRpcServerTransferTest, InboundAuthorizerRevokedSenderRejectedAgain) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-rev-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "gated.bin", 96 * 1024);

    falcon::daemon::rpc::ConnectsPermissionStore grants;
    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 16 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 16 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);
    pair.receiver.set_inbound_authorizer(
        [&grants](const std::string& peer) {
            return grants.check(peer,
                                falcon::net::DeviceCapability::kFileTransfer);
        });

    const std::string peer = device_id_from_seed("dev-a");
    grants.grant(peer, falcon::net::DeviceCapability::kFileTransfer, "tester");
    json first = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(first.contains("id"));
    std::string status;
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, first["id"], status));
    ASSERT_EQ(status, "done");

    grants.revoke(peer, falcon::net::DeviceCapability::kFileTransfer,
                  "tester");
    json second = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({peer, src.generic_string()})));
    ASSERT_TRUE(second.contains("id"));
    const std::string id2 = second["id"];
    ASSERT_TRUE(wait_transfer_terminal(pair.sender, id2, status));
    EXPECT_EQ(status, "refused");
    falcon::daemon::rpc::TransferRecord send_row;
    ASSERT_TRUE(pair.sender.record_snapshot(id2, send_row));
    EXPECT_EQ(send_row.reason, "unauthorized");

    // 第二次请求零台账零落盘；第一份成品原样在位
    falcon::daemon::rpc::TransferRecord recv_row;
    EXPECT_FALSE(pair.receiver.record_snapshot(id2, recv_row));
    EXPECT_TRUE(std::filesystem::exists(recv_dir / "gated.bin"));
    EXPECT_FALSE(std::filesystem::exists(recv_dir / "gated.bin.part"));
    std::filesystem::remove_all(tmp);
}

/// 未设授权门 = 既有行为不变（回归守卫：授权面默认收起）
TEST(JsonRpcServerTransferTest, NoInboundAuthorizerKeepsLegacyAccept) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-legacy-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "legacy.bin", 64 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 16 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 16 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    TransferLoopbackPair pair(scfg, rcfg);  // 不调 set_inbound_authorizer

    json submitted = rpc_outcome_json(pair.sender.submit_transfer(
        json::array({"peer-b", src.generic_string()})));
    ASSERT_TRUE(submitted.contains("id")) << submitted.dump();
    std::string status;
    ASSERT_TRUE(
        wait_transfer_terminal(pair.sender, submitted["id"], status));
    EXPECT_EQ(status, "done");
    ASSERT_TRUE(std::filesystem::exists(recv_dir / "legacy.bin"));
    EXPECT_EQ(file_sha256(recv_dir / "legacy.bin"), expect_sha);
    std::filesystem::remove_all(tmp);
}

/// 伪造/缺 from 的 OFFER 同形走 default-deny：手工构造帧直投接收侧，
/// REFUSE(unauthorized) 可在发送侧拦到（门先于 auto_accept/name/size 校验）
TEST(JsonRpcServerTransferTest, ForgedOfferWithoutGrantRefusedBeforeState) {
    const auto tmp = std::filesystem::temp_directory_path()
                     / ("falcon-xfer-auth-forge-" + std::to_string(getpid()));
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";

    falcon::daemon::rpc::ConnectsPermissionStore grants;  // 空表
    falcon::daemon::rpc::TransferService::Config scfg;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferTransport ta, tb;
    falcon::daemon::rpc::TransferService sender(scfg), receiver(rcfg);
    falcon::daemon::rpc::wire_loopback_transport(ta, tb);
    std::mutex frames_mu;
    std::vector<std::vector<uint8_t>> sender_frames;
    ta.deliver = [&](const std::vector<uint8_t>& f) {
        {
            std::lock_guard<std::mutex> lock(frames_mu);
            sender_frames.push_back(f);
        }
        sender.enqueue_inbound(f);
    };
    tb.deliver = [&](const std::vector<uint8_t>& f) {
        receiver.enqueue_inbound(f);
    };
    sender.bind_transport(&ta);
    receiver.bind_transport(&tb);
    receiver.set_inbound_authorizer([&grants](const std::string& peer) {
        return grants.check(peer,
                            falcon::net::DeviceCapability::kFileTransfer);
    });

    // 形状合法但无 from 字段（缺 from 同空串 → default-deny 拒绝）
    receiver.enqueue_inbound(falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t-forge"},
                   {"name", "forge.bin"},
                   {"size", 4},
                   {"sha256", std::string(64, 'a')},
                   {"chunk", 1024}}));

    // 形状合法、from 是合法但未获准的 64-hex
    receiver.enqueue_inbound(falcon::daemon::rpc::make_transfer_frame(
        0x01, json{{"id", "t-forge2"},
                   {"from", device_id_from_seed("dev-b")},
                   {"name", "forge2.bin"},
                   {"size", 4},
                   {"sha256", std::string(64, 'b')},
                   {"chunk", 1024}}));

    // 同步锚：两帧的 REFUSE 都回到发送侧（不猜 worker 时序）。锁只在
    // 读取瞬间持有——sleep 必须在锁外，否则 worker 的 deliver 被饿死
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        {
            std::lock_guard<std::mutex> lock(frames_mu);
            if (sender_frames.size() >= 2u) break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(sender_frames.size(), 2u);

    for (int i = 0; i < 2; ++i) {
        std::vector<std::vector<uint8_t>> frames;
        {
            std::lock_guard<std::mutex> lock(frames_mu);
            frames = sender_frames;
        }
        std::uint8_t type = 0;
        nlohmann::json body;
        std::vector<uint8_t> payload;
        ASSERT_TRUE(falcon::daemon::rpc::parse_transfer_frame(
            frames[static_cast<std::size_t>(i)], type, body, payload));
        EXPECT_EQ(type, 0x03);  // REFUSE
        EXPECT_EQ(body["reason"], "unauthorized");
        EXPECT_EQ(body["id"], i == 0 ? "t-forge" : "t-forge2");
    }
    // 接收侧零状态：无台账行、无落盘目录
    EXPECT_TRUE(receiver.records_snapshot().empty());
    EXPECT_FALSE(std::filesystem::exists(recv_dir));
    std::filesystem::remove_all(tmp);
}

/// falcon.connectionCheck（UI-D2D-001 在线探针）：台账 endpoint 缺失 →
/// offline + 重配对文案（非错误，UI 置灰数据源）；探活成功 →
/// online/direct "rpc probe ok"；失败 → offline "rpc probe failed"；
/// 未配探针 + 有 endpoint → -32000；未知设备 -32000 / 缺参 -32602；
/// connectionStatus 行携带 endpoint 字段（置灰判定的另一数据源）。
TEST(JsonRpcServerConnectionTest, ConnectionCheckRpcProbeSeam) {
    falcon::daemon::rpc::PairingService pairing(
        pairing_store_path("check-probe").generic_string());
    json started = rpc_outcome_json(pairing.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    // NAS 本地流入册：无 endpoint（本地确认/旧台账路径）
    json confirmed = rpc_outcome_json(pairing.confirm_pairing(
        json::array({started["code"], "书房笔记本", "dev3"})));
    ASSERT_TRUE(confirmed.contains("paired"));

    falcon::daemon::rpc::DeviceConnectionService service;
    service.set_pairing_service(&pairing);

    // endpoint 缺失：offline + 原因文案（不是错误）
    json checked = rpc_outcome_json(service.check_device(json::array({"dev3"})));
    EXPECT_EQ(checked["state"], "offline");
    EXPECT_EQ(checked["endpoint"], "");
    EXPECT_EQ(checked["detail"], "no endpoint known; re-pair with endpoint");
    json status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["summary"]["offline"], 1);
    ASSERT_EQ(status["devices"].size(), 1u);
    EXPECT_EQ(status["devices"][0]["endpoint"], "");

    // 未知设备 → -32000；缺参 → -32602
    json unknown = rpc_outcome_json(service.check_device(json::array({"no-such"})));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    json bad = rpc_outcome_json(service.check_device(json::array()));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);

    // pair_enter 回环入册一台带 endpoint 的设备（fake 泵；应答侧经
    // params[1] 学到发起侧自报基址）
    falcon::daemon::rpc::PairingService peer(
        pairing_store_path("check-probe-peer").generic_string(), 120);
    json started2 = rpc_outcome_json(peer.start_pairing(json::array()));
    ASSERT_TRUE(started2.contains("code"));
    falcon::daemon::rpc::PairingService initiator(
        pairing_store_path("check-probe-init").generic_string(), 120);
    initiator.set_pair_pump([&peer](const std::string&,
                                    const std::string& frame_hex)
                                -> falcon::daemon::rpc::RpcDispatchOutcome {
        return peer.pair_exchange(json::array({frame_hex, "10.0.0.2:6800"}));
    });
    json entered = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(started2["code"].get<std::string>()),
                     "10.0.0.9:6800"})));
    ASSERT_TRUE(entered.contains("state")) << entered.dump();
    ASSERT_EQ(initiator.devices().size(), 1u);
    ASSERT_EQ(peer.devices().size(), 1u);
    // 发起侧学到拨号基址；应答侧学到自报基址；pairStatus 同源暴露
    EXPECT_EQ(initiator.devices()[0].endpoint, "10.0.0.9:6800");
    EXPECT_EQ(peer.devices()[0].endpoint, "10.0.0.2:6800");
    json ps = peer.pair_status(json::array());
    ASSERT_EQ(ps["devices"].size(), 1u);
    EXPECT_EQ(ps["devices"][0]["endpoint"], "10.0.0.2:6800");

    // 台账 JSON 往返：endpoint 落盘、重实例恢复
    const auto init_store =
        pairing_store_path("check-probe-init").generic_string();
    {
        falcon::daemon::rpc::PairingService reloaded(init_store, 120);
        ASSERT_EQ(reloaded.devices().size(), 1u);
        EXPECT_EQ(reloaded.devices()[0].endpoint, "10.0.0.9:6800");
    }

    // 探针缝：注入 fake probe 逐态翻转（服务需挂在 initiator 台账上）
    falcon::daemon::rpc::DeviceConnectionService probed;
    probed.set_pairing_service(&initiator);
    const std::string dev_id = initiator.devices()[0].id;

    // 未配探针 + 有 endpoint → -32000（诚实面，不静默 offline）
    json noprobe = rpc_outcome_json(probed.check_device(json::array({dev_id})));
    ASSERT_TRUE(noprobe.contains("error")) << noprobe.dump();
    EXPECT_EQ(noprobe["error"]["code"], -32000);
    EXPECT_NE(noprobe["error"]["message"].get<std::string>().find("probe"),
              std::string::npos);

    std::atomic<bool> last_probe_ok{false};
    probed.set_rpc_probe([&last_probe_ok](const std::string& endpoint) {
        EXPECT_EQ(endpoint, "10.0.0.9:6800");
        return last_probe_ok.load();
    });
    // 失败 → offline + rpc probe failed
    json down = rpc_outcome_json(probed.check_device(json::array({dev_id})));
    EXPECT_EQ(down["state"], "offline");
    EXPECT_EQ(down["detail"], "rpc probe failed");
    // 成功 → online/direct + rpc probe ok，汇总对应
    last_probe_ok = true;
    json up = rpc_outcome_json(probed.check_device(json::array({dev_id})));
    EXPECT_EQ(up["state"], "online");
    EXPECT_EQ(up["path"], "direct");
    EXPECT_EQ(up["detail"], "rpc probe ok");
    json s2 = rpc_outcome_json(probed.connection_status(json::array()));
    EXPECT_EQ(s2["summary"]["online"], 1);
    EXPECT_EQ(s2["summary"]["direct"], 1);
}

/// UI-D2D-001 全链路（两台真 daemon 回环 HTTP）：真配对（pair 泵随帧
/// 自报基址 → 双向台账互学 endpoint）→ A 经 RPC 提交已下载文件 → 帧泵
/// 传输（OFFER/CHUNK/ACK/DONE/RESULT 走 falcon.transferFrame）→ B 落盘
/// → SHA-256 与源文件一致；离线/无路由路径由单元测试覆盖。
TEST(JsonRpcServerTransferTest, TransferOverRpcFramesHttpEndToEnd) {
    const auto tmp = d2d_tmp_dir("e2e");
    std::filesystem::remove_all(tmp);
    const auto recv_dir = tmp / "received";
    const auto src = make_random_file(tmp / "src", "e2e 报告.bin", 300 * 1024);
    const std::string expect_sha = file_sha256(src);

    falcon::DownloadEngine ea, eb;
    falcon::daemon::rpc::JsonRpcServerConfig cga;
    cga.listen_port = 0;  // 未配 secret：临时传输面的默认姿势（header 注记）
    falcon::daemon::rpc::JsonRpcServerConfig cgb;
    cgb.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer sa(&ea, cga);
    falcon::daemon::rpc::JsonRpcServer sb(&eb, cgb);

    falcon::daemon::rpc::PairingService pa(
        pairing_store_path("e2e-t-init").generic_string(), 120);
    falcon::daemon::rpc::PairingService pb(
        pairing_store_path("e2e-t-peer").generic_string(), 120);

    falcon::daemon::rpc::TransferService::Config scfg;
    scfg.chunk_size = 64 * 1024;
    scfg.max_frame_bytes = 128 * 1024;
    falcon::daemon::rpc::TransferService::Config rcfg;
    rcfg.chunk_size = 64 * 1024;
    rcfg.max_frame_bytes = 128 * 1024;
    rcfg.save_dir = recv_dir.generic_string();
    falcon::daemon::rpc::TransferService xa(scfg);
    falcon::daemon::rpc::TransferService xb(rcfg);

    // 生产同形装配（main.cpp 接线同构）：resolve 扫台账、入站投汇、
    // 出站 JsonRpcClient POST falcon.transferFrame（无 secret、随帧
    // 自报本端基址）
    auto make_deps = [&](const std::string& self_base,
                         falcon::daemon::rpc::PairingService* ledger,
                         falcon::daemon::rpc::TransferService* sink) {
        falcon::daemon::rpc::RpcTransferTransport::Deps deps;
        deps.self_endpoint = self_base;
        deps.resolve_endpoint = [ledger](const std::string& device_id)
            -> std::string {
            for (const auto& d : ledger->devices()) {
                if (d.id == device_id) return d.endpoint;
            }
            return {};
        };
        deps.inbound_sink = [sink](const std::vector<uint8_t>& f) {
            sink->enqueue_inbound(f);
        };
        deps.post_frame =
            [self_base](const std::string& endpoint,
                        const std::string& frame_hex,
                        const std::string&)
                -> falcon::daemon::rpc::RpcDispatchOutcome {
            std::string base = endpoint;
            if (base.rfind("http://", 0) != 0) base = "http://" + base;
            while (!base.empty() && base.back() == '/') base.pop_back();
            const std::string url =
                base.size() >= 8
                        && base.compare(base.size() - 8, 8, "/jsonrpc") == 0
                    ? base
                    : base + "/jsonrpc";
            falcon::daemon::rpc::JsonRpcClientConfig cfg;
            cfg.url = url;
            cfg.secret.clear();
            cfg.timeout_seconds = 10;
            falcon::daemon::rpc::JsonRpcClient client(cfg);
            falcon::daemon::rpc::JsonRpcError err;
            auto r = client.call("falcon.transferFrame",
                                 json::array({frame_hex, self_base}), &err);
            if (!r) {
                return falcon::daemon::rpc::RpcDispatchFailure{
                    err.code, err.message};
            }
            return *r;
        };
        return deps;
    };

    ASSERT_TRUE(sa.start());
    ASSERT_TRUE(sb.start());
    const std::string a_base = "127.0.0.1:" + std::to_string(sa.port());
    const std::string b_base = "127.0.0.1:" + std::to_string(sb.port());

    falcon::daemon::rpc::RpcTransferTransport ra(make_deps(a_base, &pa, &xa));
    falcon::daemon::rpc::RpcTransferTransport rb(make_deps(b_base, &pb, &xb));
    xa.bind_transport(&ra.transport());
    xa.set_submit_observer([&ra](const std::string& id,
                                 const std::string& device) {
        ra.observe_submit(id, device);
    });
    xb.bind_transport(&rb.transport());

    sa.set_pairing_service(&pa);
    sb.set_pairing_service(&pb);
    sa.set_transfer_service(&xa);
    sb.set_transfer_service(&xb);
    sa.set_transfer_transport(&ra);
    sb.set_transfer_transport(&rb);

    // 真配对（发起泵随帧自报 a_base → 应答侧台账学到发起侧基址）
    json started = jsonrpc_call(
        "127.0.0.1", sb.port(),
        {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.pairStart"},
         {"params", json::array()}});
    ASSERT_TRUE(started.contains("result")) << started.dump();
    const std::string code = started["result"]["code"];

    pa.set_pair_pump([&a_base](const std::string& base_url,
                               const std::string& frame_hex) {
        falcon::daemon::rpc::JsonRpcClientConfig cfg;
        cfg.url = "http://" + base_url + "/jsonrpc";
        cfg.timeout_seconds = 10;
        falcon::daemon::rpc::JsonRpcClient client(cfg);
        falcon::daemon::rpc::JsonRpcError err;
        // 随帧自报本端基址（main.cpp 生产泵同形）
        auto r = client.call("falcon.pairExchange",
                             json::array({frame_hex, a_base}), &err);
        if (!r) {
            return json{{"error",
                         json{{"code", err.code},
                              {"message", err.message}}}};
        }
        return *r;
    });
    json entered = rpc_outcome_json(pa.pair_enter(json::array({pairing_code_body(code), b_base})));
    ASSERT_TRUE(entered.contains("state")) << entered.dump();
    ASSERT_EQ(pa.devices().size(), 1u);
    EXPECT_EQ(pa.devices()[0].endpoint, b_base);
    ASSERT_EQ(pb.devices().size(), 1u);
    EXPECT_EQ(pb.devices()[0].endpoint, a_base);
    const std::string dev_b = entered["device"]["id"];

    // A 经 RPC 提交（台账 device id + 本地路径）
    json submitted = jsonrpc_call(
        "127.0.0.1", sa.port(),
        {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.transferSubmit"},
         {"params", json::array({dev_b, src.generic_string()})}});
    ASSERT_TRUE(submitted.contains("result")) << submitted.dump();
    const std::string tid = submitted["result"]["id"];
    EXPECT_EQ(submitted["result"]["direction"], "send");

    // 轮询 A 状态面到终态；接收侧同 id done + SHA-256 一致
    std::string final_status;
    for (int i = 0; i < 500; ++i) {
        falcon::daemon::rpc::TransferRecord r;
        if (xa.record_snapshot(tid, r) && r.status != "queued" &&
            r.status != "sending") {
            final_status = r.status;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    EXPECT_EQ(final_status, "done");

    const auto dest = recv_dir / "e2e 报告.bin";
    ASSERT_TRUE(std::filesystem::exists(dest));
    EXPECT_EQ(file_sha256(dest), expect_sha);
    falcon::daemon::rpc::TransferRecord recv_row;
    ASSERT_TRUE(xb.record_snapshot(tid, recv_row));
    EXPECT_EQ(recv_row.direction, "receive");
    EXPECT_EQ(recv_row.status, "done");
    EXPECT_EQ(recv_row.transferred, recv_row.size);

    int entries = 0;
    for (const auto& e : std::filesystem::directory_iterator(recv_dir)) {
        (void)e;
        ++entries;
    }
    EXPECT_EQ(entries, 1);  // 只有成品，无 .part

    std::filesystem::remove_all(tmp);
}

// ---- DDC-008b/008c 能力门：X-Falcon-Device 自报身份按设备授权 ----

namespace {

/// 门测试专用协议处理器（与覆盖测试 StubHandler 同形）：test:// 即刻
/// 完成，addUri 成功路径离线可复现
class GateProbeHandler final : public falcon::IProtocolHandler,
                             public falcon::test::LegacyTestHandlerMixin<GateProbeHandler> {
public:
    std::string protocol_name() const override { return "test"; }

    std::vector<std::string> supported_schemes() const override { return {"test"}; }

    bool can_handle(const std::string& url) const override {
        return url.rfind("test://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "stub.bin";
        info.total_size = 100;
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->update_progress(100, 100, 0);
        task->set_status(falcon::TaskStatus::Completed);
    }

    void pause(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Paused);
    }

    void resume(falcon::DownloadTask::Ptr task, falcon::IEventListener*) override {
        task->set_status(falcon::TaskStatus::Downloading);
    }

    void cancel(falcon::DownloadTask::Ptr task) override {
        task->set_status(falcon::TaskStatus::Cancelled);
    }

    bool supports_resume() const override { return true; }
};

/// 门测试机架：引擎（GateProbeHandler）+ 授权表 + 服务器（能力门 →
/// store.check）已组装。grant_nas/grant_browse 决定测试设备（固定
/// device()）预授哪个家族；browse_service 可空（浏览面用例注入）
struct CapabilityGateRig {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::ConnectsPermissionStore store;
    std::unique_ptr<falcon::daemon::rpc::JsonRpcServer> server;

    CapabilityGateRig(bool grant_nas, bool grant_browse,
                      falcon::daemon::rpc::BrowseService* browse_service = nullptr) {
        engine.register_handler(std::make_unique<GateProbeHandler>());
        falcon::daemon::rpc::JsonRpcServerConfig cfg;
        cfg.listen_port = 0;
        cfg.secret = "t";  // token:t 才会被剥离（同 ListDir 测试约定）
        cfg.bind_address = "127.0.0.1";
        server = std::make_unique<falcon::daemon::rpc::JsonRpcServer>(&engine, cfg);
        server->set_capability_gate(
            [this](const std::string& peer, falcon::net::DeviceCapability cap) {
                return store.check(peer, cap);
            });
        if (browse_service) server->set_browse_service(browse_service);
        if (grant_nas) {
            store.grant(device(), falcon::net::DeviceCapability::kNasTaskManage,
                        "test-admin");
        }
        if (grant_browse) {
            store.grant(device(), falcon::net::DeviceCapability::kStorageBrowse,
                        "test-admin");
        }
    }

    bool start() { return server->start(); }
    uint16_t port() const { return server->port(); }
    std::string device() const { return device_id_from_seed("gate-dev"); }
};

} // namespace

/// 门未设 = 既有行为不变：带 X-Falcon-Device 头照常放行（头无消费方）
TEST(JsonRpcServerCapabilityGateTest, UnsetGateKeepsLegacyAcceptWithDeviceHeader) {
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<GateProbeHandler>());
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/legacy"})})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", server.port(), add,
                                       device_id_from_seed("some-dev"));
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_FALSE(resp["result"].get<std::string>().empty());
}

/// 门已设：缺头 / 未授设备同形 -32002，引擎零任务（拒绝先于分发触达）；
/// 未列入家族的方法（getGlobalStat）不受门约束，缺头照样可达
TEST(JsonRpcServerCapabilityGateTest, GateRefusesMissingHeaderAndForeignDevice) {
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false);
    ASSERT_TRUE(rig.start());

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/deny"})})}};

    json no_hdr = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, "");
    ASSERT_TRUE(no_hdr.contains("error")) << no_hdr.dump();
    EXPECT_EQ(no_hdr["error"]["code"], -32002);

    json foreign = jsonrpc_call_as_device("127.0.0.1", rig.port(), add,
                                          device_id_from_seed("stranger"));
    ASSERT_TRUE(foreign.contains("error")) << foreign.dump();
    EXPECT_EQ(foreign["error"]["code"], -32002);

    EXPECT_TRUE(rig.engine.get_all_tasks().empty());

    json stat = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.daemon.stats"},
                 {"params", json::array({"token:t"})}};
    json stat_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), stat, "");
    EXPECT_TRUE(stat_resp.contains("result")) << stat_resp.dump();
}

/// 授准设备：addUri → gid → tellStatus 全链放行（任务管理面）
TEST(JsonRpcServerCapabilityGateTest, GrantedDeviceAddsAndInspects) {
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/ok"})})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, dev);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    const std::string gid = resp["result"].get<std::string>();

    json tell = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.task.get"},
                 {"params", json::array({"token:t", gid})}};
    json tell_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), tell, dev);
    ASSERT_TRUE(tell_resp.contains("result")) << tell_resp.dump();
    EXPECT_TRUE(tell_resp["result"].is_object());
}

/// 撤权即刻生效：后续任务操作 -32002（default-deny）；拒绝路径不动
/// 任务本体——重授后同一 gid 仍可查
TEST(JsonRpcServerCapabilityGateTest, RevokeRefusesOpsAndTaskStaysIntact) {
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json add = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/revoke"})})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, dev);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    const std::string gid = resp["result"].get<std::string>();

    rig.store.revoke(dev, falcon::net::DeviceCapability::kNasTaskManage,
                     "test-admin");

    json pause = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.task.pause"},
                  {"params", json::array({"token:t", gid})}};
    json denied = jsonrpc_call_as_device("127.0.0.1", rig.port(), pause, dev);
    ASSERT_TRUE(denied.contains("error")) << denied.dump();
    EXPECT_EQ(denied["error"]["code"], -32002);

    // 重授（新版本）：任务未被拒绝路径破坏
    rig.store.grant(dev, falcon::net::DeviceCapability::kNasTaskManage,
                    "test-admin");
    json tell = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.task.get"},
                 {"params", json::array({"token:t", gid})}};
    json tell_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), tell, dev);
    EXPECT_TRUE(tell_resp.contains("result")) << tell_resp.dump();
}

/// 家族隔离（任务面 → 浏览面）：kNasTaskManage 授权不覆盖
/// falcon.listDir/listStorages，未授家族同 -32002（缺头亦然）
TEST(JsonRpcServerCapabilityGateTest, TaskGrantDoesNotCoverBrowseFamily) {
    BrowseTempRoot root("gatenobrowse");
    falcon::daemon::rpc::BrowseService service(root.root.generic_string());
    CapabilityGateRig rig(/*grant_nas=*/true, /*grant_browse=*/false, &service);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json list = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                 {"params", json::array({"token:t", "/"})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), list, dev);
    ASSERT_TRUE(resp.contains("error")) << resp.dump();
    EXPECT_EQ(resp["error"]["code"], -32002);

    json storages = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.listStorages"},
                     {"params", json::array({"token:t"})}};
    json storages_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), storages, dev);
    ASSERT_TRUE(storages_resp.contains("error")) << storages_resp.dump();
    EXPECT_EQ(storages_resp["error"]["code"], -32002);

    json no_hdr = jsonrpc_call_as_device("127.0.0.1", rig.port(), list, "");
    ASSERT_TRUE(no_hdr.contains("error"));
    EXPECT_EQ(no_hdr["error"]["code"], -32002);
}

/// 浏览面授准（DDC-008c）：listDir 放行；任务面未授反向隔离（addUri
/// 仍拒）；越界路径落到内容围栏（-32000，非门 -32002——两层互不冒充）
TEST(JsonRpcServerCapabilityGateTest, BrowseGrantAllowsListDirAndEscapeStillContained) {
    BrowseTempRoot root("gatebrowse");
    falcon::daemon::rpc::BrowseService service(root.root.generic_string());
    CapabilityGateRig rig(/*grant_nas=*/false, /*grant_browse=*/true, &service);
    ASSERT_TRUE(rig.start());
    const std::string dev = rig.device();

    json list = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.listDir"},
                 {"params", json::array({"token:t", "/"})}};
    json resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), list, dev);
    ASSERT_TRUE(resp.contains("result")) << resp.dump();
    EXPECT_EQ(resp["result"]["path"], "/");
    ASSERT_EQ(resp["result"]["entries"].size(), 2u);

    json add = {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.task.create"},
                {"params", json::array({"token:t", json::array({"test://gate/browse-dev"})})}};
    json add_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), add, dev);
    ASSERT_TRUE(add_resp.contains("error")) << add_resp.dump();
    EXPECT_EQ(add_resp["error"]["code"], -32002);

    json esc = {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.listDir"},
                {"params", json::array({"token:t", "/../../etc"})}};
    json esc_resp = jsonrpc_call_as_device("127.0.0.1", rig.port(), esc, dev);
    ASSERT_TRUE(esc_resp.contains("error")) << esc_resp.dump();
    EXPECT_EQ(esc_resp["error"]["code"], -32000);
}
