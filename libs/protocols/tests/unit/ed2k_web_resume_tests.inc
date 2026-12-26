//==============================================================================
// ED2K-006：链接网页源（|s=http(s)://…|）委托下载 + 内容校验
//==============================================================================

/// 网页源替身处理器：被注册表路由后把载荷写落到影子任务输出路径并置
/// Completed（真 HTTP 处理器的最小行为面：download 同步、终态自驱动）
class FakeWebHandler final : public falcon::IProtocolHandler,
                             public falcon::ITransferSessionProvider {
public:
    explicit FakeWebHandler(std::vector<uint8_t> content,
                            bool serve_ok = true)
        : content_(std::move(content)), serve_ok_(serve_ok) {}

    std::string protocol_name() const override { return "http"; }

    std::vector<std::string> supported_schemes() const override {
        return {"http"};
    }

    bool can_handle(const std::string& url) const override {
        return url.rfind("http://", 0) == 0;
    }

    falcon::FileInfo get_file_info(const std::string& url,
                                   const DownloadOptions&) override {
        falcon::FileInfo info;
        info.url = url;
        info.filename = "web.bin";
        info.total_size = content_.size();
        info.supports_resume = true;
        return info;
    }

    void download(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {
        ++legacy_calls;
    }

    std::unique_ptr<falcon::TransferSession> create_session(
        const falcon::TransferSessionParameters& parameters) override {
        class Session final : public falcon::TransferSession {
        public:
            Session(falcon::TransferSessionParameters parameters,
                    FakeWebHandler& owner)
                : parameters_(std::move(parameters)), owner_(owner) {}

            const falcon::TransferSessionParameters& parameters() const noexcept override {
                return parameters_;
            }

            void run(falcon::TransferEventEmitter& events,
                     falcon::TransferWriteBarrier& writes,
                     const std::function<bool()>& cancelled) override {
                if (cancelled()) return;
                ++owner_.calls;
                owner_.last_url = parameters_.url;
                if (!owner_.serve_ok_) {
                    events.emit(falcon::TransferEventKind::Failed, 0, 0, 0,
                                "web source unreachable");
                    return;
                }
                std::ofstream file(parameters_.output_path,
                                   std::ios::binary | std::ios::trunc);
                const bool written = writes.write([&] {
                    file.write(reinterpret_cast<const char*>(owner_.content_.data()),
                               static_cast<std::streamsize>(owner_.content_.size()));
                    file.close();
                });
                if (!written || !file) {
                    events.emit(falcon::TransferEventKind::Failed, 0, 0, 0,
                                "fake web write failed");
                    return;
                }
                events.emit(falcon::TransferEventKind::Progress,
                            owner_.content_.size(), owner_.content_.size());
                events.emit(falcon::TransferEventKind::Completed,
                            owner_.content_.size(), owner_.content_.size());
            }

        private:
            falcon::TransferSessionParameters parameters_;
            FakeWebHandler& owner_;
        };
        return std::make_unique<Session>(parameters, *this);
    }

    void pause(falcon::DownloadTask::Ptr) override {}
    void resume(falcon::DownloadTask::Ptr, falcon::IEventListener*) override {}
    void cancel(falcon::DownloadTask::Ptr) override {}

    bool supports_resume() const override { return true; }
    int priority() const override { return 10; }

    std::atomic<int> calls{0};
    std::atomic<int> legacy_calls{0};
    std::string last_url;

private:
    std::vector<uint8_t> content_;
    bool serve_ok_;
};

/// 网页源链路公共件：链接带 |s=http://…| 字段 + 注册表挂替身处理器
struct WebSourceRig {
    falcon::ProtocolRegistry registry;
    ED2KHandler handler;
    FakeWebHandler* web = nullptr;

    WebSourceRig(std::vector<uint8_t> content, bool serve_ok = true) {
        auto owned = std::make_unique<FakeWebHandler>(std::move(content),
                                                      serve_ok);
        web = owned.get();
        registry.register_handler(std::move(owned));
        handler.set_protocol_registry(&registry);
    }

    static std::string link_for(const std::vector<uint8_t>& payload,
                                const std::string& extra_fields) {
        return "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
               "|" + to_hex(md4(payload)) + "|" + extra_fields + "|/";
    }
};

struct NativeSessionOutcome {
    bool completed = false;
    std::string error;
};

static NativeSessionOutcome run_native_ed2k_session(ED2KHandler& handler,
                                                    const std::string& link,
                                                    const std::string& out) {
    falcon::TransferSessionParameters params;
    params.task = falcon::TaskKey{"ed2k-web-chain", 1};
    params.generation = 1;
    params.url = link;
    params.output_path = out;
    auto session = handler.create_session(params);
    NativeSessionOutcome out_state;
    falcon::TransferEventGate gate(
        params.task, params.generation,
        [&](const falcon::TransferEvent& ev) {
            if (ev.kind == falcon::TransferEventKind::Completed) {
                out_state.completed = true;
            } else if (ev.kind == falcon::TransferEventKind::Failed) {
                out_state.error = ev.value;
            }
        });
    falcon::TransferEventEmitter emitter(params.task, params.generation, gate);
    falcon::TransferWriteBarrier barrier;
    try {
        session->run(emitter, barrier, [] { return false; });
    } catch (const std::exception& e) {
        out_state.completed = false;
        out_state.error = e.what();
    }
    return out_state;
}

TEST(Ed2kWebSourceChainTest, WebSourceOnlyCompletesViaDelegation)
{
    const auto payload = pattern_payload(4096);
    WebSourceRig rig(payload);
    const std::string link = WebSourceRig::link_for(
        payload, "s=http://web.invalid/payload.bin");
    const std::string out =
        "/tmp/falcon-ed2k-web-" + std::to_string(::getpid()) + ".out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(rig.handler, link, out);
    ASSERT_TRUE(res.completed) << res.error;
    EXPECT_EQ(1, rig.web->calls.load());
    EXPECT_EQ("http://web.invalid/payload.bin", rig.web->last_url);

    std::ifstream file(out, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(payload.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, WebSourceByteCorruptionRejected)
{
    auto corrupt = pattern_payload(4096);
    const auto hash = md4(corrupt);
    corrupt[0] ^= 0xFF;

    WebSourceRig rig(corrupt);
    const std::string link = "ed2k://|file|payload.bin|4096|" + to_hex(hash) +
                             "|s=http://web.invalid/payload.bin|/";
    const std::string out = "/tmp/falcon-ed2k-web-corrupt.out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(rig.handler, link, out);
    EXPECT_FALSE(res.completed);
    EXPECT_NE(std::string::npos, res.error.find("MD4 mismatch")) << res.error;
    EXPECT_FALSE(std::filesystem::exists(out));
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, WebSourceSizeMismatchRejected)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    auto short_payload = payload;
    short_payload.resize(2048);

    WebSourceRig rig(short_payload);
    const std::string link = "ed2k://|file|payload.bin|4096|" + to_hex(hash) +
                             "|s=http://web.invalid/payload.bin|/";
    const std::string out = "/tmp/falcon-ed2k-web-short.out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(rig.handler, link, out);
    EXPECT_FALSE(res.completed);
    EXPECT_NE(std::string::npos, res.error.find("size mismatch")) << res.error;
    EXPECT_FALSE(std::filesystem::exists(out));
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, WebSourceFallsBackAfterPeerFailure)
{
    const auto payload = pattern_payload(4096);
    WebSourceRig rig(payload);
    const std::string link = WebSourceRig::link_for(
        payload, "sources,127.0.0.1:1|s=http://web.invalid/payload.bin");
    const std::string out =
        "/tmp/falcon-ed2k-web-fallback-" + std::to_string(::getpid()) + ".out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(rig.handler, link, out);
    ASSERT_TRUE(res.completed) << res.error;
    EXPECT_EQ(1, rig.web->calls.load());
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, PeerSourceCompletesWithoutTouchingWebSource)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    WebSourceRig rig(payload);
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" + std::to_string(peer.port()) +
        "|s=http://web.invalid/payload.bin|/";
    const std::string out =
        "/tmp/falcon-ed2k-peer-first-" + std::to_string(::getpid()) + ".out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(rig.handler, link, out);
    ASSERT_TRUE(res.completed) << res.error;
    EXPECT_EQ(0, rig.web->calls.load())
        << "web source must not be requested when peer source completes";
    std::remove(out.c_str());
}

TEST(Ed2kWebSourceChainTest, WebSourceWithoutRegistryFails)
{
    const auto payload = pattern_payload(4096);
    ED2KHandler handler;  // do not inject registry
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(md4(payload)) + "|s=http://web.invalid/payload.bin|/";
    const std::string out = "/tmp/falcon-ed2k-web-noreg.out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(handler, link, out);
    EXPECT_FALSE(res.completed);
    EXPECT_NE(std::string::npos, res.error.find("registry is unavailable"))
        << res.error;
    EXPECT_FALSE(std::filesystem::exists(out));
}

TEST(Ed2kWebSourceChainTest, WebSourceWithoutHttpHandlerFails)
{
    const auto payload = pattern_payload(4096);
    falcon::ProtocolRegistry registry;  // empty registry
    ED2KHandler handler;
    handler.set_protocol_registry(&registry);
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(md4(payload)) + "|s=http://web.invalid/payload.bin|/";
    const std::string out = "/tmp/falcon-ed2k-web-nohandler.out";
    std::remove(out.c_str());

    auto res = run_native_ed2k_session(handler, link, out);
    EXPECT_FALSE(res.completed);
    EXPECT_NE(std::string::npos, res.error.find("no TransferSession provider"))
        << res.error;
    EXPECT_FALSE(std::filesystem::exists(out));
}

//==============================================================================
// ED2K-007：下载进度持久化——重启后从已校验块续传
//==============================================================================

/// 两块测试文件：块 0 = kTestPartSize，块 1 = tail 字节；返回载荷与分
/// 块哈希集（与被测客户端的分块法同源）
static std::pair<std::vector<uint8_t>, std::vector<std::array<uint8_t, 16>>>
make_two_block_fixture(size_t tail) {
    auto payload =
        pattern_payload(static_cast<size_t>(kTestPartSize) + tail);
    std::vector<std::array<uint8_t, 16>> blocks;
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin(),
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize))));
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize),
        payload.end())));
    return {std::move(payload), std::move(blocks)};
}

TEST(Ed2kPeerResumeTest, PreverifiedBlocksAreNotRequested)
{
    auto [payload, blocks] = make_two_block_fixture(1000);
    const auto hash = hash_of_hashes(blocks);  // 多分片文件哈希 = 哈希之哈希
    FakePeer peer(FakePeer::Mode::kServe, hash, payload, blocks);
    ASSERT_TRUE(peer.ready());

    Ed2kPeerClientConfig config;
    config.preverified_blocks = {0};
    std::vector<uint32_t> verified_cb;
    config.on_block_verified = [&](uint32_t block) {
        verified_cb.push_back(block);
    };
    uint64_t sink_min = ~0ull;
    uint64_t sink_end = 0;
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", peer.port(), hash, payload.size(),
        [&](uint64_t offset, const uint8_t*, size_t len) {
            sink_min = std::min(sink_min, offset);
            sink_end = std::max(sink_end, offset + len);
            return true;
        },
        {}, nullptr, config);
    ASSERT_TRUE(result.ok) << result.error;
    // 块 0 从未上电视角：请求区间全部落在块 0 末尾之后
    ASSERT_FALSE(peer.ranges_served().empty());
    for (const auto& [start, end] : peer.ranges_served()) {
        EXPECT_GE(start, kTestPartSize) << "preverified block was requested";
    }
    // 落盘面只覆盖块 1：起点在块 0 末尾，终点到文件尾
    EXPECT_EQ(kTestPartSize, sink_min);
    EXPECT_EQ(payload.size(), sink_end);
    // 只有块 1 走了「收齐即验」；块 0 的已验信任来自调用方
    ASSERT_EQ(1u, verified_cb.size());
    EXPECT_EQ(1u, verified_cb[0]);
}

TEST(Ed2kPeerResumeTest, FullyPreverifiedCompletesWithoutPeerContact)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    // 单块文件整块预验：驱动循环无未验块 → 不发起任何连接（对端端口
    // 恒拒连也能成功）
    Ed2kPeerClientConfig config;
    config.preverified_blocks = {0, 7, 99};  // 越界条目宽松忽略
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        "127.0.0.1", 1, hash, payload.size(),
        [](uint64_t, const uint8_t*, size_t) { return true; }, {}, nullptr,
        config);
    ASSERT_TRUE(result.ok) << result.error;
}

TEST(Ed2kResumeChainTest, InterruptedDownloadResumesFromVerifiedBlocks)
{
    auto [payload, blocks] = make_two_block_fixture(400000);
    const auto hash = hash_of_hashes(blocks);  // 多分片文件哈希 = 哈希之哈希

    const std::string out =
        "/tmp/falcon-ed2k-resume-" + std::to_string(::getpid()) + ".out";
    const std::string sidecar = out + ".falcon.ed2k";
    std::remove(out.c_str());
    std::remove(sidecar.c_str());

    // 会话 1（「重启」前）：块 0 完整交付即断连 → 任务失败，但块 0 已
    // 验且落盘、边车在
    {
        FakePeer peer1(FakePeer::Mode::kCloseAfterBlock0, hash, payload,
                       blocks);
        ASSERT_TRUE(peer1.ready());
        ED2KHandler handler;
        const std::string link =
            "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
            "|" + to_hex(hash) + "|sources,127.0.0.1:" +
            std::to_string(peer1.port()) + "|/";
        auto task = std::make_shared<DownloadTask>(9104001u, link,
                                                   DownloadOptions{});
        task->set_output_path(out);
        handler.download(task, nullptr);
        ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(60000)))
            << "task did not reach terminal state";
        ASSERT_EQ(TaskStatus::Failed, task->status())
            << "interrupted session must fail: " << task->error_message();

        std::ifstream side(sidecar, std::ios::binary);
        ASSERT_TRUE(side) << "resume sidecar missing after interrupted "
                             "session";
        const std::string content{std::istreambuf_iterator<char>(side),
                                  std::istreambuf_iterator<char>()};
        EXPECT_NE(std::string::npos, content.find("verified 0"))
            << "sidecar: " << content;
        EXPECT_EQ(std::string::npos, content.find("verified 0,1"))
            << "block 1 must not be claimed verified: " << content;
    }

    // 会话 2（「重启」后）：全新 handler 实例 + 全新 peer——进程重启的
    // 进程内等价物（续传状态全部在盘）。从已验块 0 续传收尾块 1
    {
        FakePeer peer2(FakePeer::Mode::kServe, hash, payload, blocks);
        ASSERT_TRUE(peer2.ready());
        ED2KHandler handler;
        const std::string link =
            "ed2k://|file|payload.bin|" + std::to_string(payload.size()) +
            "|" + to_hex(hash) + "|sources,127.0.0.1:" +
            std::to_string(peer2.port()) + "|/";
        auto task = std::make_shared<DownloadTask>(9104002u, link,
                                                   DownloadOptions{});
        task->set_output_path(out);
        handler.download(task, nullptr);
        ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(60000)))
            << "task did not reach terminal state";
        ASSERT_EQ(TaskStatus::Completed, task->status())
            << task->error_message();
        // 续传证明：块 0 区间从未被重新请求
        ASSERT_FALSE(peer2.ranges_served().empty());
        for (const auto& [start, end] : peer2.ranges_served()) {
            EXPECT_GE(start, kTestPartSize)
                << "preverified block was re-requested after restart";
        }
        // 全文件字节一致
        std::ifstream file(out, std::ios::binary);
        std::vector<char> have(payload.size());
        file.read(have.data(), static_cast<std::streamsize>(payload.size()));
        ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
            << "output file size mismatch";
        EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
            << "resumed bytes diverged from fixture";
        // 完成即清边车
        std::ifstream side(sidecar, std::ios::binary);
        EXPECT_FALSE(side.good()) << "sidecar must be removed on completion";
    }

    std::remove(out.c_str());
    std::remove(sidecar.c_str());
}

TEST(Ed2kResumeChainTest, ResumeStateMismatchStartsFresh)
{
    const auto payload = pattern_payload(4096);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    const std::string out =
        "/tmp/falcon-ed2k-resume-stale-" + std::to_string(::getpid()) +
        ".out";
    const std::string sidecar = out + ".falcon.ed2k";
    std::remove(out.c_str());
    std::remove(sidecar.c_str());
    // 异己边车（哈希对不上 = 旧任务残留）：整份作废，全新下载
    {
        std::ofstream side(sidecar, std::ios::binary | std::ios::trunc);
        side << "falcon-ed2k-resume v1\nhash "
             << "00000000000000000000000000000000"
             << "\nsize " << payload.size() << "\npart " << kTestPartSize
             << "\nverified 0\n";
        ASSERT_TRUE(side.good());
    }

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" + std::to_string(peer.port()) +
        "|/";
    auto task = std::make_shared<DownloadTask>(9104003u, link,
                                               DownloadOptions{});
    task->set_output_path(out);
    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(30000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status())
        << task->error_message();
    // 全新下载证明：块 0 区间被重新请求过
    bool block0_requested = false;
    for (const auto& [start, end] : peer.ranges_served()) {
        if (start < kTestPartSize) {
            block0_requested = true;
        }
    }
    EXPECT_TRUE(block0_requested) << "stale state must not suppress "
                                     "block 0 requests";
    std::ifstream side(sidecar, std::ios::binary);
    EXPECT_FALSE(side.good()) << "sidecar must be removed on completion";

    std::remove(out.c_str());
    std::remove(sidecar.c_str());
}
