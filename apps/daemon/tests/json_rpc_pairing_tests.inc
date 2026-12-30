// ---- 设备配对（todo NAS-012）：falcon.pair* 五方法 ---------------------

namespace {

/// 配对测试的台账临时路径（一用例一 tag；gtest_discover_tests 一用例一
/// 进程 pid 天然隔离，单进程全量跑时 tag 兜底防串扰）
std::filesystem::path pairing_store_path(const char* tag) {
    return std::filesystem::temp_directory_path()
           / ("falcon-pair-" + std::string(tag) + "-"
              + std::to_string(getpid()) + ".json");
}

/// 配对码形状门：FLCN-XXXXX-XXXXX，正文取自无歧义字符表
bool pairing_code_shape_ok(const std::string& code) {
    constexpr const char* kAlphabet = "23456789ABCDEFGHJKMNPQRSTUVWXYZ";
    if (code.size() != 16 || code.substr(0, 5) != "FLCN-") return false;
    if (code[10] != '-') return false;
    for (int i : {5, 6, 7, 8, 9, 11, 12, 13, 14, 15}) {
        if (!std::strchr(kAlphabet, code[static_cast<std::size_t>(i)])) {
            return false;
        }
    }
    return true;
}

} // namespace

TEST(JsonRpcServerPairingTest, PairingCodeShapeAndNormalization) {
    const std::string code = falcon::daemon::rpc::make_pairing_code();
    EXPECT_TRUE(pairing_code_shape_ok(code)) << code;
    // 归一化容忍小写 / 漏杠 / 空格（手抄输入）
    const std::string body = code.substr(5, 5) + code.substr(11, 5);
    std::string sloppy;
    for (char c : body) {
        sloppy += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    sloppy.insert(sloppy.size() / 2, 1, ' ');
    EXPECT_EQ(falcon::daemon::rpc::normalize_pairing_code(sloppy), body);
    EXPECT_EQ(falcon::daemon::rpc::normalize_pairing_code(""), "");
}

TEST(JsonRpcServerPairingTest, StartConfirmStatusRoundTrip) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("roundtrip").generic_string());
    server.set_pairing_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 错码拒绝（会话在场）
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result"));
    const std::string code = started["result"]["code"];
    EXPECT_TRUE(pairing_code_shape_ok(code));
    EXPECT_GT(started["result"]["ttl_seconds"].get<int>(), 0);

    json wrong = call("falcon.pairConfirm",
                      json::array({"FLCN-00000-00000", "书房笔记本"}));
    ASSERT_TRUE(wrong.contains("error"));
    EXPECT_NE(std::string(wrong["error"]["message"]).find("配对码不正确"),
              std::string::npos);

    // 正码入册 → 状态可见（session confirmed + 设备台账）
    json ok = call("falcon.pairConfirm",
                   json::array({code, "书房笔记本", "dev-bookroom"}));
    ASSERT_TRUE(ok.contains("result")) << ok.dump();
    EXPECT_EQ(ok["result"]["paired"], true);
    EXPECT_EQ(ok["result"]["device"]["id"], "dev-bookroom");

    json status = call("falcon.pairStatus", json::array());
    ASSERT_TRUE(status.contains("result"));
    EXPECT_EQ(status["result"]["session"]["state"], "confirmed");
    ASSERT_EQ(status["result"]["devices"].size(), 1u);
    EXPECT_EQ(status["result"]["devices"][0]["name"], "书房笔记本");

    // 会话确认后再确认：码仍有效（同会话重复入册 = 改名更新，不重复占行）
    json again = call("falcon.pairConfirm",
                      json::array({code, "书房笔记本（改名）", "dev-bookroom"}));
    ASSERT_TRUE(again.contains("result"));
    json status2 = call("falcon.pairStatus", json::array());
    ASSERT_EQ(status2["result"]["devices"].size(), 1u);
    EXPECT_EQ(status2["result"]["devices"][0]["name"], "书房笔记本（改名）");
}

TEST(JsonRpcServerPairingTest, ExpiredSessionRejectedByInjectedClock) {
    auto now = std::make_shared<std::int64_t>(1000);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("expired").generic_string(), 60,
        [now] { return *now; });

    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    EXPECT_EQ(started["expires_at"].get<std::int64_t>(), 1060);

    // 有效期内可确认
    const std::string code = started["code"];
    json ok = rpc_outcome_json(service.confirm_pairing(json::array({code, "a", "dev-a"})));
    ASSERT_TRUE(ok.contains("paired"));

    // 越过有效期：会话即刻作废（惰性清扫）+ 状态里 session 为 null
    *now = 1061;
    json status = service.pair_status(json::array());
    EXPECT_TRUE(status["session"].is_null());
    json late = rpc_outcome_json(service.confirm_pairing(json::array({code, "b", "dev-b"})));
    ASSERT_TRUE(late.contains("error"));
    EXPECT_NE(std::string(late["error"]["message"]).find("过期"),
              std::string::npos);
    // 迟到确认不得入册
    EXPECT_EQ(service.pair_status(json::array())["devices"].size(), 1u);
}

TEST(JsonRpcServerPairingTest, StartSupersedesPreviousCode) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("supersede").generic_string());
    json first = rpc_outcome_json(service.start_pairing(json::array()));
    json second = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(first.contains("code") && second.contains("code"));
    const std::string code1 = first["code"];
    const std::string code2 = second["code"];
    EXPECT_NE(code1, code2);

    json stale = rpc_outcome_json(service.confirm_pairing(json::array({code1, "旧对端"})));
    ASSERT_TRUE(stale.contains("error"));
    EXPECT_NE(std::string(stale["error"]["message"]).find("配对码不正确"),
              std::string::npos);
    json fresh = rpc_outcome_json(service.confirm_pairing(json::array({code2, "新对端"})));
    EXPECT_TRUE(fresh.contains("paired"));
    EXPECT_EQ(service.pair_status(json::array())["devices"].size(), 1u);
}

TEST(JsonRpcServerPairingTest, CancelAndAbsentSessionAndBadParams) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("cancel").generic_string());

    // 无会话确认 → 清晰报错；坏参数 → -32602
    json absent = rpc_outcome_json(service.confirm_pairing(json::array({"FLCN-AAAAA-BBBBB", "x"})));
    ASSERT_TRUE(absent.contains("error"));
    EXPECT_EQ(absent["error"]["code"], -32000);
    json bad = rpc_outcome_json(service.confirm_pairing(json::array({"", "x"})));
    EXPECT_EQ(bad["error"]["code"], -32602);
    json no_name = rpc_outcome_json(service.confirm_pairing(json::array({"FLCN-AAAAA-BBBBB", ""})));
    EXPECT_EQ(no_name["error"]["code"], -32602);

    // 发起 → 取消 → 确认失效；再取消幂等成功
    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    const std::string code = started["code"];
    json cancelled = service.cancel_pairing(json::array());
    EXPECT_TRUE(cancelled.contains("cancelled"));
    EXPECT_TRUE(service.pair_status(json::array())["session"].is_null());
    json dead = rpc_outcome_json(service.confirm_pairing(json::array({code, "x"})));
    EXPECT_TRUE(dead.contains("error"));
    EXPECT_TRUE(service.cancel_pairing(json::array()).contains("cancelled"));
}

TEST(JsonRpcServerPairingTest, DevicesPersistAcrossRestartAndRemove) {
    const auto path = pairing_store_path("persist").generic_string();
    {
        falcon::daemon::rpc::PairingService service(path);
        json started = rpc_outcome_json(service.start_pairing(json::array()));
        const std::string code = started["code"];
        json ok = rpc_outcome_json(service.confirm_pairing(json::array({code, "台式机", "dev-desk"})));
        ASSERT_TRUE(ok.contains("paired"));
    }
    // 新实例从台账文件恢复
    {
        falcon::daemon::rpc::PairingService service(path);
        json status = service.pair_status(json::array());
        ASSERT_EQ(status["devices"].size(), 1u);
        EXPECT_EQ(status["devices"][0]["id"], "dev-desk");
        EXPECT_EQ(status["devices"][0]["name"], "台式机");
        // 新实例无会话（会话不持久化——过期语义由本机时钟驱动）
        EXPECT_TRUE(status["session"].is_null());

        json removed = rpc_outcome_json(service.remove_device(json::array({"dev-desk"})));
        ASSERT_TRUE(removed.contains("removed"));
        EXPECT_EQ(removed["devices"].size(), 0u);
        json unknown = rpc_outcome_json(service.remove_device(json::array({"dev-desk"})));
        EXPECT_EQ(unknown["error"]["code"], -32000);
    }
    // 移除同样落盘
    {
        falcon::daemon::rpc::PairingService service(path);
        EXPECT_EQ(service.pair_status(json::array())["devices"].size(), 0u);
    }
}

namespace {

/// DDC-005 测试侧发起身份：固定种子派生（身份可预期，断言对端公钥入册）
falcon::net::PairingIdentityKey test_initiator_identity(uint8_t seed_byte) {
    std::array<uint8_t, 32> seed{};
    seed.fill(seed_byte);
    falcon::connects::DeviceIdentity id;
    if (!falcon::connects::identity_from_seed(seed, id)) {
        ADD_FAILURE() << "identity_from_seed failed";
    }
    falcon::net::PairingIdentityKey key;
    key.public_key = id.public_key;
    key.secret_key = id.secret_key;
    return key;
}

std::string frames_to_hex(const std::vector<uint8_t>& data) {
    static const char* kDigits = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out.push_back(kDigits[b >> 4]);
        out.push_back(kDigits[b & 0x0f]);
    }
    return out;
}

/// 手输码（屏幕上带杠的完整形态）→ 归一化正文（pairEnter 的口令）
std::string pairing_code_body(const std::string& code) {
    return code.substr(5, 5) + code.substr(11, 5);
}

/// hex 帧 → 线上字节（pairExchange 回帧解码；空串/奇数长返回空）
std::vector<uint8_t> hex_to_frame_bytes(const std::string& hex) {
    std::vector<uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>(
            std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

/// Ed25519 公钥 hex（64 字符）形状门
bool device_id_hex_shape_ok(const std::string& id) {
    if (id.size() != 64) return false;
    for (char c : id) {
        if (!std::isxdigit(static_cast<unsigned char>(c))) return false;
    }
    return true;
}

template <std::size_t N>
std::string frames_to_hex(const std::array<uint8_t, N>& data) {
    return frames_to_hex(std::vector<uint8_t>(data.begin(), data.end()));
}

} // namespace

/// DDC-005 真实协议回环：测试侧起一个真发起方（SPAKE2 + Ed25519），
/// 经 HTTP JSON-RPC 把帧泵进 daemon 应答侧；完成后设备以**验签通过的
/// 对端公钥**入册（非任何自报字段），状态翻转 confirmed。
TEST(JsonRpcServerPairingTest, PairExchangeLoopbackRegistersVerifiedDevice) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-loopback").generic_string());
    server.set_pairing_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // daemon 生成码（应答侧交换同帧挂起）
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result")) << started.dump();
    const std::string code = started["result"]["code"];

    // 测试侧发起方：同码 + 固定种子身份
    const auto peer_identity = test_initiator_identity(0x5E);
    // DLC-107b: connects pairing initiator — one invitation round trip.
    falcon::connects::PairingInitiator initiator(
        falcon::connects::DeviceIdentity{peer_identity.public_key,
                                         peer_identity.secret_key});
    falcon::connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation(code, invitation),
              falcon::connects::PairingStatus::kOk);
    json r1 = call("falcon.pairExchange",
                   json::array({frames_to_hex(
                       falcon::connects::encode_pairing_invitation(invitation))}));
    ASSERT_TRUE(r1.contains("result")) << r1.dump();
    EXPECT_EQ(r1["result"]["state"], "confirmed");
    ASSERT_EQ(r1["result"]["frames"].size(), 1u);

    // The verified peer key in the ledger matches the initiator's public key.
    falcon::connects::PairingResponse response;
    ASSERT_TRUE(falcon::connects::decode_pairing_response(
        hex_to_frame_bytes(r1["result"]["frames"][0].get<std::string>()), response));
    falcon::connects::PairingResult pairing_result;
    EXPECT_EQ(initiator.complete(response, pairing_result),
              falcon::connects::PairingStatus::kOk);
    EXPECT_EQ(pairing_result.peer_public_key, response.responder_public_key);
    EXPECT_EQ(r1["result"]["device"]["id"], frames_to_hex(peer_identity.public_key));
    EXPECT_NE(std::string(r1["result"]["device"]["name"]).find("FLCN-"),
              std::string::npos);

    // 状态面（同一数据源）：session confirmed + 设备入册
    json status = call("falcon.pairStatus", json::array());
    ASSERT_TRUE(status.contains("result"));
    EXPECT_EQ(status["result"]["session"]["state"], "confirmed");
    ASSERT_EQ(status["result"]["devices"].size(), 1u);
    EXPECT_EQ(status["result"]["devices"][0]["id"],
              frames_to_hex(peer_identity.public_key));

    // 单次使用：完成后同码重放被拒并给出原因
    json replay = call("falcon.pairExchange", json::array({frames_to_hex(
        falcon::connects::encode_pairing_invitation(invitation))}));
    ASSERT_TRUE(replay.contains("error"));
    EXPECT_NE(std::string(replay["error"]["message"]).find("already used"),
              std::string::npos);
    // 台账不因重放变化
    json status2 = call("falcon.pairStatus", json::array());
    ASSERT_EQ(status2["result"]["devices"].size(), 1u);
}

/// 错码：确认 MAC 失败，原因经 RPC 回传，码计次且不入册
TEST(JsonRpcServerPairingTest, PairExchangeWrongCodeFailsWithReason) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-wrong").generic_string());
    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    std::string wrong = started["code"].get<std::string>();
    // 末字符换成字符表里的另一个符号（同形状、不同码）
    const char replacement =
        wrong.back() == 'Z' ? 'Y' : 'Z';
    wrong.back() = replacement;

    // DLC-107b: connects initiator with the wrong code must be rejected by the
    // responder with a typed reason, and nothing is registered.
    const auto key = test_initiator_identity(0x11);
    falcon::connects::PairingInitiator initiator(
        falcon::connects::DeviceIdentity{key.public_key, key.secret_key});
    falcon::connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation(wrong, invitation),
              falcon::connects::PairingStatus::kOk);
    json r1 = rpc_outcome_json(service.pair_exchange(json::array({frames_to_hex(
        falcon::connects::encode_pairing_invitation(invitation))})));
    ASSERT_TRUE(r1.contains("error")) << r1.dump();
    EXPECT_EQ(r1["error"]["code"], -32000);
    EXPECT_NE(r1["error"]["message"].get<std::string>().find("confirmation"),
              std::string::npos) << r1.dump();
    // pairStatus 仍报失败原因且台账为空
    json status = rpc_outcome_json(service.pair_status(json::array()));
    ASSERT_TRUE(status.contains("devices"));
    EXPECT_TRUE(status["devices"].empty());
    EXPECT_NE(status["session"]["error"].get<std::string>().find("confirmation"),
              std::string::npos) << status.dump();
}

TEST(JsonRpcServerPairingTest, PairExchangeExpiredAndAbsentReasons) {
    auto now = std::make_shared<std::int64_t>(1000);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-expired").generic_string(), 60,
        [now] { return *now; });

    // 无会话
    json absent = rpc_outcome_json(service.pair_exchange(json::array({"01"})));
    ASSERT_TRUE(absent.contains("error"));
    EXPECT_EQ(absent["error"]["code"], -32000);
    EXPECT_NE(absent["error"]["message"].get<std::string>().find("No active pairing session"),
              std::string::npos);

    json started = rpc_outcome_json(service.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    *now = 1061; // 越过会话/码窗 TTL
    json late = rpc_outcome_json(service.pair_exchange(json::array({"01"})));
    ASSERT_TRUE(late.contains("error"));
    EXPECT_NE(late["error"]["message"].get<std::string>().find("No active pairing session"),
              std::string::npos);
}

/// 坏参数：非法 hex / 空帧 → -32602
TEST(JsonRpcServerPairingTest, PairExchangeBadFrameParams) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("proto-badparams").generic_string());
    rpc_outcome_json(service.start_pairing(json::array()));
    json odd = rpc_outcome_json(service.pair_exchange(json::array({"abc"}))); // 奇数长度
    ASSERT_TRUE(odd.contains("error"));
    EXPECT_EQ(odd["error"]["code"], -32602);
    json empty = rpc_outcome_json(service.pair_exchange(json::array({""})));
    EXPECT_EQ(empty["error"]["code"], -32602);
    json missing = rpc_outcome_json(service.pair_exchange(json::array()));
    EXPECT_EQ(missing["error"]["code"], -32602);
}

/// DDC-004a 发起侧：两台 daemon 的 PairingService 经回环假泵互泵
///（B 出码，A pairEnter），双向台账各记对方 + 对端码窗被消费
TEST(JsonRpcServerPairingTest, PairEnterLoopbackRegistersBothLedgers) {
    falcon::daemon::rpc::PairingService peer(
        pairing_store_path("enter-peer").generic_string(), 120);
    json started = rpc_outcome_json(peer.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));

    falcon::daemon::rpc::PairingService initiator(
        pairing_store_path("enter-init").generic_string(), 120);
    initiator.set_pair_pump([&peer](const std::string&, const std::string& frame_hex)
                                -> falcon::daemon::rpc::RpcDispatchOutcome {
        return peer.pair_exchange(json::array({frame_hex}));
    });
    json res = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(started["code"].get<std::string>()), "peer://"})));
    ASSERT_TRUE(res.contains("state")) << res.dump();
    EXPECT_EQ(res["state"], "completed");
    // 入册身份 = 验签通过的对端公钥 hex + 设备码显示名
    EXPECT_TRUE(device_id_hex_shape_ok(res["device"]["id"].get<std::string>()));
    EXPECT_NE(res["device"]["name"].get<std::string>().find("FLCN-"),
              std::string::npos);

    // 对端（应答侧）台账：本发起方已入册 + 会话 confirmed
    json ps = peer.pair_status(json::array());
    EXPECT_EQ(ps["session"]["state"], "confirmed");
    ASSERT_EQ(ps["devices"].size(), 1u);
    EXPECT_TRUE(device_id_hex_shape_ok(ps["devices"][0]["id"].get<std::string>()));

    // 发起侧台账：对端已入册（1 台）
    json is = initiator.pair_status(json::array());
    ASSERT_EQ(is["devices"].size(), 1u);
    EXPECT_EQ(is["devices"][0]["id"], res["device"]["id"]);

    // 单次使用：同码再入被对端准入闸拒（already used），台账不变
    json again = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(started["code"].get<std::string>()), "peer://"})));
    ASSERT_TRUE(again.contains("error"));
    EXPECT_EQ(again["error"]["code"], -32000);
    EXPECT_NE(again["error"]["message"].get<std::string>().find("already used"),
              std::string::npos);
    EXPECT_EQ(initiator.devices().size(), 1u);
    EXPECT_EQ(peer.devices().size(), 1u);
}

/// DDC-004a 错码：对端确认失败回 -32000 清晰原因，双向均不入册；
/// 对端码窗计次（后续帧被拒）
TEST(JsonRpcServerPairingTest, PairEnterWrongCodeFailsBothSides) {
    falcon::daemon::rpc::PairingService peer(
        pairing_store_path("enter-wrong-peer").generic_string(), 120);
    json started = rpc_outcome_json(peer.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    // 末字符换成字符表里的另一个符号（同形状、不同码）
    std::string wrong = started["code"].get<std::string>();
    wrong.back() = wrong.back() == 'Z' ? 'Y' : 'Z';

    falcon::daemon::rpc::PairingService initiator(
        pairing_store_path("enter-wrong-init").generic_string(), 120);
    initiator.set_pair_pump([&peer](const std::string&, const std::string& frame_hex)
                                -> falcon::daemon::rpc::RpcDispatchOutcome {
        return peer.pair_exchange(json::array({frame_hex}));
    });
    json res = rpc_outcome_json(initiator.pair_enter(
        json::array({pairing_code_body(wrong), "peer://"})));
    ASSERT_TRUE(res.contains("error")) << res.dump();
    EXPECT_EQ(res["error"]["code"], -32000);
    EXPECT_NE(res["error"]["message"].get<std::string>().find("confirmation"),
              std::string::npos);

    // 双向台账都空（失败不计入册）
    EXPECT_EQ(initiator.devices().size(), 0u);
    EXPECT_EQ(peer.devices().size(), 0u);
    // 对端会话 failed + 原因；发起侧无码窗（无会话可言）
    json ps = peer.pair_status(json::array());
    EXPECT_EQ(ps["session"]["state"], "failed");
    json is = initiator.pair_status(json::array());
    EXPECT_TRUE(is["session"].is_null());
}

/// DDC-004a 参数与泵缝校验：缺参/空码 -32602；未接线 -32000
TEST(JsonRpcServerPairingTest, PairEnterParamAndPumpValidation) {
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("enter-params").generic_string());

    json missing = rpc_outcome_json(service.pair_enter(json::array({"FLCN-AAAAA-BBBBB"})));
    ASSERT_TRUE(missing.contains("error"));
    EXPECT_EQ(missing["error"]["code"], -32602);

    json no_pump = rpc_outcome_json(service.pair_enter(json::array({"FLCN-AAAAA-BBBBB", "peer://"})));
    ASSERT_TRUE(no_pump.contains("error"));
    EXPECT_EQ(no_pump["error"]["code"], -32000);
    EXPECT_NE(no_pump["error"]["message"].get<std::string>().find("pump"),
              std::string::npos);

    service.set_pair_pump([](const std::string&, const std::string&) {
        return falcon::daemon::rpc::RpcDispatchFailure{-32000, "down"};
    });
    json empty_code = rpc_outcome_json(service.pair_enter(json::array({"!!!", "peer://"})));
    ASSERT_TRUE(empty_code.contains("error"));
    EXPECT_EQ(empty_code["error"]["code"], -32602);
}

/// DDC-004a 全链路：两台 daemon（两个真 JsonRpcServer 回环端口）+
/// 生产同形泵（JsonRpcClient、无 secret），验证 pairExchange 免 token
/// 通路；其余方法 token 闸不变
TEST(JsonRpcServerPairingTest, PairEnterHttpEndToEndBetweenTwoServers) {
    falcon::DownloadEngine ea, eb;
    falcon::daemon::rpc::JsonRpcServerConfig cga;
    cga.listen_port = 0;
    cga.secret = "secret-a";
    falcon::daemon::rpc::JsonRpcServerConfig cgb;
    cgb.listen_port = 0;
    cgb.secret = "secret-b";
    falcon::daemon::rpc::JsonRpcServer sa(&ea, cga);
    falcon::daemon::rpc::JsonRpcServer sb(&eb, cgb);
    falcon::daemon::rpc::PairingService pa(
        pairing_store_path("e2e-init").generic_string(), 120);
    falcon::daemon::rpc::PairingService pb(
        pairing_store_path("e2e-peer").generic_string(), 120);
    sa.set_pairing_service(&pa);
    sb.set_pairing_service(&pb);
    ASSERT_TRUE(sa.start());
    ASSERT_TRUE(sb.start());

    const std::string b_base =
        "127.0.0.1:" + std::to_string(sb.port());
    auto call_b = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:secret-b"));
        return jsonrpc_call("127.0.0.1", sb.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };
    json started = call_b("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result")) << started.dump();
    const std::string code = started["result"]["code"];

    // 生产同形泵：每帧一个 JsonRpcClient，无 secret（免 token 通路）
    pa.set_pair_pump([](const std::string& base_url, const std::string& frame_hex)
                         -> falcon::daemon::rpc::RpcDispatchOutcome {
        falcon::daemon::rpc::JsonRpcClientConfig cfg;
        cfg.url = "http://" + base_url + "/jsonrpc";
        cfg.timeout_seconds = 10;
        falcon::daemon::rpc::JsonRpcClient client(cfg);
        falcon::daemon::rpc::JsonRpcError err;
        auto r = client.call("falcon.pairExchange",
                             json::array({frame_hex}), &err);
        if (!r) {
            return falcon::daemon::rpc::RpcDispatchFailure{err.code, err.message};
        }
        return *r;
    });
    json res = rpc_outcome_json(pa.pair_enter(json::array({code, b_base})));
    ASSERT_TRUE(res.contains("state")) << res.dump();
    EXPECT_EQ(res["state"], "completed");

    // 免 token 只对 pairExchange 生效：无 token 直打对端 pairExchange
    // 可达（错误码是业务层而非 -32001）；tellStatus 无 token 仍 -32001
    json exempt = jsonrpc_call(
        "127.0.0.1", sb.port(),
        {{"jsonrpc", "2.0"}, {"id", 2}, {"method", "falcon.pairExchange"},
         {"params", json::array({"00"})}});
    ASSERT_TRUE(exempt.contains("error"));
    EXPECT_NE(exempt["error"]["code"], -32001);
    json gated = jsonrpc_call(
        "127.0.0.1", sb.port(),
        {{"jsonrpc", "2.0"}, {"id", 3}, {"method", "falcon.task.get"},
         {"params", json::array({"x"})}});
    ASSERT_TRUE(gated.contains("error"));
    EXPECT_EQ(gated["error"]["code"], -32001);

    // 发起侧状态面经 HTTP 读（带 token）
    auto call_a = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:secret-a"));
        return jsonrpc_call("127.0.0.1", sa.port(),
                            {{"jsonrpc", "2.0"}, {"id", 4},
                             {"method", method}, {"params", params}});
    };
    json status_a = call_a("falcon.pairStatus", json::array());
    ASSERT_TRUE(status_a.contains("result")) << status_a.dump();
    ASSERT_EQ(status_a["result"]["devices"].size(), 1u);
    EXPECT_EQ(status_a["result"]["devices"][0]["id"], res["device"]["id"]);

    // 方法清单：pair 族现 7 个（含 pairEnter）
    json listed = call_a("system.listMethods", json::array());
    ASSERT_TRUE(listed.contains("result"));
    int pair_methods = 0;
    for (const auto& m : listed["result"]) {
        if (m.get<std::string>().rfind("falcon.pair", 0) == 0) ++pair_methods;
    }
    EXPECT_EQ(pair_methods, 7);
}

/// DDC-004a 两进程 e2e 暴露的信封钉子：pairExchange 失败态的 error 是
/// 纯字符串（{"state":"failed","error":"..."}），HTTP 信封必须转成
/// JSON-RPC error（code -32000 + 原文案）而非 value() 抛 306 → -32603
TEST(JsonRpcServerPairingTest, PairExchangeStringErrorBecomesRpcErrorOverHttp) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService service(
        pairing_store_path("string-error").generic_string());
    server.set_pairing_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result"));
    std::string wrong = started["result"]["code"].get<std::string>();
    wrong.back() = wrong.back() == 'Z' ? 'Y' : 'Z';

    // DLC-107b: connects initiator with the wrong code — the service-level
    // {state:failed, error:"<字符串>"} must surface over HTTP as -32000 with
    // the confirmation-failed wording, not a generic internal error.
    const auto key = test_initiator_identity(0x3C);
    falcon::connects::PairingInitiator initiator(
        falcon::connects::DeviceIdentity{key.public_key, key.secret_key});
    falcon::connects::PairingInvitation invitation;
    ASSERT_EQ(initiator.create_invitation(wrong, invitation),
              falcon::connects::PairingStatus::kOk);
    json r1 = call("falcon.pairExchange", json::array({frames_to_hex(
        falcon::connects::encode_pairing_invitation(invitation))}));
    ASSERT_TRUE(r1.contains("error")) << r1.dump();
    EXPECT_EQ(r1["error"]["code"], -32000);
    EXPECT_NE(r1["error"]["message"].get<std::string>().find("confirmation"),
              std::string::npos) << r1.dump();
}


TEST(JsonRpcServerPairingTest, MethodsListedAndServiceUnavailableError) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    // 未注入服务：-32603，与 browse 族同语义
    json req = {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "falcon.pairStart"},
                {"params", json::array()}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32603);

    // 方法已登记（system.listMethods 含七个 pair 方法，DDC-004a 起）
    json lm = {{"jsonrpc", "2.0"}, {"id", 2},
               {"method", "system.listMethods"}, {"params", json::array()}};
    json listed = jsonrpc_call("127.0.0.1", server.port(), lm);
    ASSERT_TRUE(listed.contains("result"));
    int pair_methods = 0;
    for (const auto& m : listed["result"]) {
        const std::string name = m.get<std::string>();
        if (name.rfind("falcon.pair", 0) == 0) ++pair_methods;
    }
    EXPECT_EQ(pair_methods, 7);
}

TEST(JsonRpcServerPairingTest, WebConsoleHtmlContainsPairingCard) {
    const std::string html = falcon::daemon::rpc::web_console_html();
    EXPECT_NE(html.find("pair-card"), std::string::npos);
    EXPECT_NE(html.find("发起配对"), std::string::npos);
    EXPECT_NE(html.find("falcon.pairStatus"), std::string::npos);
    EXPECT_NE(html.find("falcon.pairStart"), std::string::npos);
}

// UI-UX-010: 与 fnOS 原型四屏对齐，仅暴露真实 RPC 并明示演示边界
TEST(JsonRpcServerPairingTest, WebConsoleScreensMatchFnosRealRpcBoundary) {
    const std::string html = falcon::daemon::rpc::web_console_html();
    for (const char* token : {
             "data-screen=\"tasks\"", "data-screen=\"history\"",
             "data-screen=\"browse\"", "data-screen=\"pair\"",
             "console-boundary", "reconnect-btn", "history-body",
             "falcon.task.active", "falcon.task.waiting", "falcon.task.stopped",
             "falcon.listDir", "falcon.listStorages", "falcon.listStorageDir",
             "falcon.pairStatus", "falcon.pairStart", "falcon.pairCancel",
             "falcon.pairRemoveDevice", "不写入设备配置"}) {
        EXPECT_NE(html.find(token), std::string::npos) << "missing: " << token;
    }
    EXPECT_EQ(html.find("falcon.uci.set"), std::string::npos);
    EXPECT_EQ(html.find("falcon.compose.deploy"), std::string::npos);
}

// ---- 设备连接状态（todo DDC-005a）：falcon.connection* 两方法 ----------

namespace {

/// 真实 UDP 回声服务（探活对端替身）：收到的数据报原样回发。
/// 析构置 stop + 关 fd（阻塞 recvfrom 立即失败）→ join。
/// 构造失败（socket/bind 少见路径）以 ok()=false 暴露——gtest 断言宏
/// 在构造函数里是 return; 非法，不得使用。
class UdpEchoServer {
public:
    UdpEchoServer() {
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return;
        sockaddr_in sa{};
        std::memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = 0;  // 临时端口
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if (::bind(fd_, reinterpret_cast<const sockaddr*>(&sa), sizeof(sa)) != 0) {
            close_fd(fd_);
            return;
        }
        sockaddr_in actual{};
#if defined(_WIN32)
        int alen = static_cast<int>(sizeof(actual));
#else
        socklen_t alen = sizeof(actual);
#endif
        if (::getsockname(fd_, reinterpret_cast<sockaddr*>(&actual), &alen) != 0) {
            close_fd(fd_);
            return;
        }
        port_ = ntohs(actual.sin_port);
        worker_ = std::thread([this] { run(); });
    }

    ~UdpEchoServer() {
        stop_ = true;
        // 关 fd 不会唤醒另一线程阻塞中的 recvfrom（Linux 实证：析构在
        // join 上挂死，worker 卡在 __skb_wait_for_more_packets）。先给
        // 自身端口发一个唤醒数据报，让 worker 醒来看到 stop_ 退出循环。
        wake_worker();
        if (worker_.joinable()) worker_.join();
        close_fd(fd_);
    }

    UdpEchoServer(const UdpEchoServer&) = delete;
    UdpEchoServer& operator=(const UdpEchoServer&) = delete;

    bool ok() const { return worker_.joinable(); }
    std::uint16_t port() const { return port_; }

private:
    void wake_worker() {
        if (fd_ < 0 || port_ == 0) return;
        int wake_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
        if (wake_fd < 0) return;
        sockaddr_in sa{};
        std::memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(port_);
        sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        ::sendto(wake_fd, "w", 1, 0,
                 reinterpret_cast<const sockaddr*>(&sa), sizeof(sa));
        close_fd(wake_fd);
    }

    static void close_fd(int& fd) {
        if (fd >= 0) {
#if defined(_WIN32)
            ::closesocket(fd);
#else
            ::close(fd);
#endif
            fd = -1;
        }
    }

private:
    void run() {
        while (!stop_) {
            char buf[2048];
            sockaddr_in from{};
#if defined(_WIN32)
            int flen = static_cast<int>(sizeof(from));
#else
            socklen_t flen = sizeof(from);
#endif
            const auto n = ::recvfrom(fd_, buf, sizeof(buf), 0,
                                      reinterpret_cast<sockaddr*>(&from), &flen);
            if (n <= 0) continue;  // 析构关 fd 后 EBADF → 循环条件退出
            ::sendto(fd_, buf, static_cast<size_t>(n), 0,
                     reinterpret_cast<const sockaddr*>(&from), flen);
        }
    }

    int fd_ = -1;
    std::uint16_t port_ = 0;
    std::atomic<bool> stop_{false};
    std::thread worker_;
};

} // namespace

/// 直连腿真实回环：台账播种 offline → 中继观察 → online/relay → 真实
/// UDP 回声探活翻 online/direct（直连优先）→ 探活失败裁掉仅剩路径 →
/// offline → 中继恢复 → 超时清扫 offline。
TEST(JsonRpcServerConnectionTest, ProbeLoopbackDirectRelayFallbackAndSweep) {
    auto now = std::make_shared<std::int64_t>(1000);
    falcon::daemon::rpc::PairingService pairing(
        pairing_store_path("conn-a").generic_string(), 300,
        [now] { return *now; });
    // 台账入册一台设备（NAS 本地流：码 + 名 + 显式 id）
    json started = rpc_outcome_json(pairing.start_pairing(json::array()));
    ASSERT_TRUE(started.contains("code"));
    json confirmed = rpc_outcome_json(pairing.confirm_pairing(
        json::array({started["code"], "书房笔记本", "dev1"})));
    ASSERT_TRUE(confirmed.contains("paired"));

    falcon::daemon::rpc::DeviceConnectionService service(
        [now] { return *now; }, /*stale_seconds=*/10);
    service.set_pairing_service(&pairing);

    // 未观察：台账播种 offline，汇总计数对应
    json status = rpc_outcome_json(service.connection_status(json::array()));
    ASSERT_EQ(status["devices"].size(), 1u);
    EXPECT_EQ(status["devices"][0]["id"], "dev1");
    EXPECT_EQ(status["devices"][0]["state"], "offline");
    EXPECT_EQ(status["devices"][0]["path"], "");
    EXPECT_EQ(status["summary"]["offline"], 1);
    EXPECT_EQ(status["summary"]["online"], 0);

    // 中继腿观察：可达 + 仅 relay 会话在位 → online/relay
    falcon::daemon::rpc::ChannelObservation relay_obs;
    relay_obs.reachable = true;
    relay_obs.using_relay = true;
    relay_obs.at = 1000;
    relay_obs.detail = "relay session";
    service.report_channel("dev1", relay_obs);
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "online");
    EXPECT_EQ(status["devices"][0]["path"], "relay");
    EXPECT_EQ(status["summary"]["relay"], 1);

    // 直连腿真实探活（回环 UDP 回声）：翻 online/direct（直连优先）
    UdpEchoServer echo;
    ASSERT_TRUE(echo.ok());
    json probed = rpc_outcome_json(service.probe_device(
        json::array({"dev1", "127.0.0.1", std::to_string(echo.port())})));
    EXPECT_EQ(probed["state"], "online");
    EXPECT_EQ(probed["path"], "direct");
    EXPECT_EQ(probed["detail"], "udp echo ok");
    EXPECT_EQ(status["summary"]["direct"], 0);  // 上一次快照不受影响
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["summary"]["direct"], 1);
    EXPECT_EQ(status["summary"]["relay"], 0);

    // 回声服务撤下（echo 已析构）：探一个无监听的回环端口（未连接 UDP
    // 不吃 ICMP 差错 → select 超时）→ 探活失败且无中继在位 → offline
    probed = rpc_outcome_json(service.probe_device(json::array({"dev1", "127.0.0.1", "1"})));
    EXPECT_EQ(probed["state"], "offline");
    EXPECT_EQ(probed["detail"], "echo timeout");
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "offline");
    EXPECT_EQ(status["summary"]["offline"], 1);

    // 中继恢复：可达 + relay → online/relay；时钟推过 stale 开窗 →
    // 惰性清扫翻 offline（detail=timeout）
    falcon::daemon::rpc::ChannelObservation relay2;
    relay2.reachable = true;
    relay2.using_relay = true;
    relay2.at = 1010;
    service.report_channel("dev1", relay2);
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "online");
    EXPECT_EQ(status["devices"][0]["path"], "relay");
    *now = 1030;  // 超过 stale_seconds=10 的无观察窗
    status = rpc_outcome_json(service.connection_status(json::array()));
    EXPECT_EQ(status["devices"][0]["state"], "offline");
    EXPECT_EQ(status["devices"][0]["path"], "");
    EXPECT_EQ(status["devices"][0]["detail"], "timeout");
    EXPECT_EQ(status["summary"]["offline"], 1);
}

/// HTTP 全链回环：配对入册 → falcon.connectionStatus 离线播种 →
/// falcon.connectionProbe 真实探活翻 online/direct → 死端口回落 offline；
/// 过滤未知 id / 探未知设备 / 坏参数各自报错。
TEST(JsonRpcServerConnectionTest, ConnectionRpcLoopbackStatusAndProbe) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    cfg.secret = "t";
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    falcon::daemon::rpc::PairingService pairing(
        pairing_store_path("conn-b").generic_string());
    falcon::daemon::rpc::DeviceConnectionService service;
    service.set_pairing_service(&pairing);
    server.set_pairing_service(&pairing);
    server.set_device_connection_service(&service);
    ASSERT_TRUE(server.start());

    auto call = [&](const char* method, json params) {
        params.insert(params.begin(), json("token:t"));
        return jsonrpc_call("127.0.0.1", server.port(),
                            {{"jsonrpc", "2.0"}, {"id", 1},
                             {"method", method}, {"params", params}});
    };

    // 配对入册（NAS 本地流）；台账同源播种进连接状态表
    json started = call("falcon.pairStart", json::array());
    ASSERT_TRUE(started.contains("result")) << started.dump();
    json confirmed = call(
        "falcon.pairConfirm",
        json::array({started["result"]["code"], "客厅 NAS", "dev2"}));
    ASSERT_TRUE(confirmed.contains("result"));

    json status = call("falcon.connectionStatus", json::array());
    ASSERT_TRUE(status.contains("result")) << status.dump();
    ASSERT_EQ(status["result"]["devices"].size(), 1u);
    EXPECT_EQ(status["result"]["devices"][0]["id"], "dev2");
    EXPECT_EQ(status["result"]["devices"][0]["state"], "offline");
    EXPECT_EQ(status["result"]["summary"]["offline"], 1);

    // 真实 UDP 回声探活经 RPC：翻 online/direct
    UdpEchoServer echo;
    ASSERT_TRUE(echo.ok());
    json probed = call("falcon.connectionProbe",
                       json::array({"dev2", "127.0.0.1",
                                    std::to_string(echo.port())}));
    ASSERT_TRUE(probed.contains("result")) << probed.dump();
    EXPECT_EQ(probed["result"]["state"], "online");
    EXPECT_EQ(probed["result"]["path"], "direct");
    status = call("falcon.connectionStatus", json::array());
    EXPECT_EQ(status["result"]["summary"]["direct"], 1);
    EXPECT_EQ(status["result"]["summary"]["online"], 1);

    // 死端口：探活失败且无中继 → offline
    probed = call("falcon.connectionProbe",
                  json::array({"dev2", "127.0.0.1", "1"}));
    ASSERT_TRUE(probed.contains("result"));
    EXPECT_EQ(probed["result"]["state"], "offline");
    EXPECT_EQ(probed["result"]["detail"], "echo timeout");

    // 错误面：过滤 id 未知 / 探未知设备 / 参数形状
    json unknown = call("falcon.connectionStatus",
                        json::array({"no-such"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    unknown = call("falcon.connectionProbe",
                   json::array({"no-such", "127.0.0.1", "1"}));
    ASSERT_TRUE(unknown.contains("error"));
    EXPECT_EQ(unknown["error"]["code"], -32000);
    json bad = call("falcon.connectionProbe", json::array({"dev2"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);
    bad = call("falcon.connectionProbe",
               json::array({"dev2", "127.0.0.1", "not-a-port"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);
    bad = call("falcon.connectionProbe",
               json::array({"dev2", "127.0.0.1", "70000"}));
    ASSERT_TRUE(bad.contains("error"));
    EXPECT_EQ(bad["error"]["code"], -32602);
}

/// 方法登记与未注入服务：system.listMethods 含两方法；未注入时
/// -32603 与 browse/pair 族同语义。
TEST(JsonRpcServerConnectionTest, MethodsListedAndServiceUnavailableError) {
    falcon::DownloadEngine engine;
    falcon::daemon::rpc::JsonRpcServerConfig cfg;
    cfg.listen_port = 0;
    falcon::daemon::rpc::JsonRpcServer server(&engine, cfg);
    ASSERT_TRUE(server.start());

    json req = {{"jsonrpc", "2.0"}, {"id", 1},
                {"method", "falcon.connectionStatus"},
                {"params", json::array()}};
    json resp = jsonrpc_call("127.0.0.1", server.port(), req);
    ASSERT_TRUE(resp.contains("error"));
    EXPECT_EQ(resp["error"]["code"], -32603);

    json lm = {{"jsonrpc", "2.0"}, {"id", 2},
               {"method", "system.listMethods"}, {"params", json::array()}};
    json listed = jsonrpc_call("127.0.0.1", server.port(), lm);
    ASSERT_TRUE(listed.contains("result"));
    int connection_methods = 0;
    for (const auto& m : listed["result"]) {
        const std::string name = m.get<std::string>();
        if (name.rfind("falcon.connection", 0) == 0) ++connection_methods;
    }
    EXPECT_EQ(connection_methods, 3);  // status / probe / check（UI-D2D-001）
}
