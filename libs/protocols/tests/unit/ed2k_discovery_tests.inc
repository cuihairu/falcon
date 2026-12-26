/* ---- 插件级闭环：无源链接经服务器发现节点完成下载（ED2K-004）---- */

/// 进程级服务器表用后即清（表跨测试存活：残留会把其他用例的
/// 「无服务器」分支变成连死端口）
struct ServerListGuard {
    ~ServerListGuard() { ed2k_set_server_list({}); }
};

/// 轮询等任务终态（ED2KHandler::download 在自己的线程驱动）
bool wait_terminal(const DownloadTask& task,
                   std::chrono::milliseconds limit) {
    const auto deadline = std::chrono::steady_clock::now() + limit;
    while (std::chrono::steady_clock::now() < deadline) {
        const auto status = task.status();
        if (status == TaskStatus::Completed || status == TaskStatus::Failed) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    return false;
}

TEST(Ed2kServerDiscoveryChainTest, NoSourceLinkCompletesViaServerDiscovery)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    // 服务器应答里混一条低 id 条目：发现面必须丢它、只把高 id 真源
    // 交给下载面
    FakeServer server(FakeServer::Mode::kServe, hash,
                      {"127.0.0.1:" + std::to_string(peer.port())});
    ASSERT_TRUE(server.ready());

    ServerListGuard guard;
    ed2k_set_server_list({"127.0.0.1:" + std::to_string(server.port())});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    auto task =
        std::make_shared<DownloadTask>(9100001u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-chain-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(30000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(out, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(payload.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
        << "output file size mismatch";
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
        << "downloaded bytes diverged";
    std::remove(out.c_str());
}

TEST(Ed2kTransferSessionTest, ExplicitPeerFileRunsThroughTaskManagerSession)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    std::remove((output + ".falcon.tmp").c_str());
    std::remove((output + ".falcon.ed2k").c_str());

    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, TaskManagerSessionResumesVerifiedBlock)
{
    auto payload = pattern_payload(static_cast<size_t>(kTestPartSize) + 400000);
    std::vector<std::array<uint8_t, 16>> blocks;
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin(),
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize))));
    blocks.push_back(md4(std::vector<uint8_t>(
        payload.begin() + static_cast<std::ptrdiff_t>(kTestPartSize),
        payload.end())));
    const auto hash = hash_of_hashes(blocks);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload, blocks);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-resume-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    const std::string partial = output + ".falcon.tmp";
    const std::string sidecar = output + ".falcon.ed2k";
    std::remove(output.c_str());
    std::remove(partial.c_str());
    std::remove(sidecar.c_str());
    {
        std::ofstream file(partial, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(file);
        file.write(reinterpret_cast<const char*>(payload.data()),
                   static_cast<std::streamsize>(kTestPartSize));
        ASSERT_TRUE(file.good());
    }
    {
        std::ofstream state(sidecar, std::ios::binary | std::ios::trunc);
        ASSERT_TRUE(state);
        state << "falcon-ed2k-resume v1\nhash " << to_hex(hash)
              << "\nsize " << payload.size() << "\npart "
              << kTestPartSize << "\nverified 0\n";
        ASSERT_TRUE(state.good());
    }

    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    ASSERT_FALSE(peer.ranges_served().empty());
    for (const auto& [start, end] : peer.ranges_served()) {
        (void)end;
        EXPECT_GE(start, kTestPartSize) << "verified block was requested again";
    }
    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    EXPECT_FALSE(std::filesystem::exists(sidecar));
    std::remove(output.c_str());
    std::remove(partial.c_str());
}

TEST(Ed2kTransferSessionTest, CancellationDoesNotPublishPartialOutput)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kStallQueue, hash, payload);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-cancel-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    const auto connect_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(10);
    while (peer.connections_served() == 0 &&
           std::chrono::steady_clock::now() < connect_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GT(peer.connections_served(), 0u);
    ASSERT_TRUE(engine.cancel_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(TaskStatus::Cancelled, task->status());
    EXPECT_FALSE(std::filesystem::exists(output));
    std::remove((output + ".falcon.tmp").c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, PauseClosesSessionAndResumeContinuesToVerifiedOutput)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kStallQueue, hash, payload);
    ASSERT_TRUE(peer.ready());

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-pause-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|sources,127.0.0.1:" +
        std::to_string(peer.port()) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    const auto connect_deadline = std::chrono::steady_clock::now() +
                                  std::chrono::seconds(10);
    while (peer.connections_served() == 0 &&
           std::chrono::steady_clock::now() < connect_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_GT(peer.connections_served(), 0u);
    ASSERT_TRUE(engine.pause_task(task->id()));
    const auto pause_deadline = std::chrono::steady_clock::now() +
                                std::chrono::seconds(10);
    while (task->status() != TaskStatus::Paused &&
           std::chrono::steady_clock::now() < pause_deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    ASSERT_EQ(TaskStatus::Paused, task->status()) << task->error_message();
    EXPECT_FALSE(std::filesystem::exists(output));

    peer.release_queue();
    ASSERT_TRUE(engine.resume_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(30)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, NoSourceLinkDiscoversPeerThroughServer)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    FakeServer server(FakeServer::Mode::kServe, hash,
                      {"127.0.0.1:" + std::to_string(peer.port())});
    ASSERT_TRUE(server.ready());

    ServerListGuard guard;
    ed2k_set_server_list(
        {"127.0.0.1:" + std::to_string(server.port())});
    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-discovery-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());

    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    EXPECT_GT(server.connections_served(), 0u);
    ASSERT_FALSE(peer.ranges_served().empty());

    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

/* ==================== Kad 查源客户端（ED2K-005） ==================== */

/// Kad 线编码器：Kad 标签形制（u8 类型 + u16 名长 + 名 + 值）与
/// 128 位 id 的 SetValueBE 块序（块 0 = 末 4 字节大端序）与服务器标签
/// 编号（UINT8=0x09/UINT64=0x0B）均不同，独立编码
class KadEnc {
public:
    void u8(uint8_t v) { b_.push_back(v); }
    void u16(uint16_t v) {
        b_.push_back(static_cast<uint8_t>(v & 0xFF));
        b_.push_back(static_cast<uint8_t>((v >> 8) & 0xFF));
    }
    void u32(uint32_t v) {
        for (int i = 0; i < 4; ++i) {
            b_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void u64(uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            b_.push_back(static_cast<uint8_t>((v >> (8 * i)) & 0xFF));
        }
    }
    void bytes(const void* data, size_t len) {
        const uint8_t* p = static_cast<const uint8_t*>(data);
        b_.insert(b_.end(), p, p + len);
    }
    /// MD4 → Kad 128 位 id（aMule CUInt128::SetValueBE：块 c =
    /// 大端序(hash[12-4c..])，WriteUInt128 再按块小端落线）
    void kad_u128(const std::array<uint8_t, 16>& hash) {
        for (int c = 0; c < 4; ++c) {
            const int off = 12 - 4 * c;
            const uint32_t word =
                (static_cast<uint32_t>(hash[off]) << 24) |
                (static_cast<uint32_t>(hash[off + 1]) << 16) |
                (static_cast<uint32_t>(hash[off + 2]) << 8) |
                static_cast<uint32_t>(hash[off + 3]);
            u32(word);
        }
    }
    /// Kad 标签：u8 类型 + u16 名长(1) + 名 id + 值
    void kad_tag_u8(uint8_t name, uint8_t v) {
        u8(0x09);
        u16(1);
        u8(name);
        u8(v);
    }
    void kad_tag_u16(uint8_t name, uint16_t v) {
        u8(0x08);
        u16(1);
        u8(name);
        u16(v);
    }
    void kad_tag_u32(uint8_t name, uint32_t v) {
        u8(0x03);
        u16(1);
        u8(name);
        u32(v);
    }
    void kad_tag_u64(uint8_t name, uint64_t v) {
        u8(0x0B);
        u16(1);
        u8(name);
        u64(v);
    }
    void kad_tag_str(uint8_t name, const std::string& v) {
        u8(0x02);
        u16(1);
        u8(name);
        u16(static_cast<uint16_t>(v.size()));
        bytes(v.data(), v.size());
    }
    const std::vector<uint8_t>& data() const { return b_; }

private:
    std::vector<uint8_t> b_;
};


/// 假 Kad 节点（ED2K-005）：单 socket UDP 环回替身——收引导（回
/// BootstrapRes：本替身 id/端口/版本 8 + 1 联系人）、收问候（回
/// HelloRes）→ 收源搜索（捕获线载荷；按模式回 SearchRes）。捕获面
/// 互斥量保护（同 FakeServer 惯例：客户端返回可能早于替身线程收尾）
uint32_t dotted_to_u32(const std::string& ip) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    std::sscanf(ip.c_str(), "%u.%u.%u.%u", &a, &b, &c, &d);
    return a | (b << 8) | (c << 16) | (d << 24);
}

class FakeKadNode {
public:
    enum class Mode {
        kServe,          ///< 正常应答（单条 type 1 直连源）
        kNoSources,      ///< SearchRes count=0（应答但无源）
        kFirewalledSource, ///< 源 type 3（buddy 中转，被测端须丢弃计数）
        kWrongTarget,    ///< 以别的目标哈希应答（被测端须过滤）
        kTagVariants,    ///< 混合标签类型（string/u64/u8 端口）应答
        kDead,           ///< 一概不应答（引导超时报错）
    };

    FakeKadNode(Mode mode, const std::array<uint8_t, 16>& file_hash,
                const std::string& source_ip, uint16_t source_tcp_port,
                uint16_t source_udp_port = 4672)
        : mode_(mode),
          file_hash_(file_hash),
          source_ip_(source_ip),
          source_tcp_port_(source_tcp_port),
          source_udp_port_(source_udp_port) {
        self_id_ = {0xA1, 0x62, 0x03, 0xF4, 0xE5, 0xD6, 0xC7, 0xB8,
                    0x09, 0x1A, 0x2B, 0x3C, 0x4D, 0x5E, 0x6F, 0x70};
        fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        ready_ = ::bind(fd_, reinterpret_cast<sockaddr*>(&addr),
                        sizeof(addr)) == 0;
        if (ready_) {
            socklen_t len = sizeof(addr);
            ::getsockname(fd_, reinterpret_cast<sockaddr*>(&addr), &len);
            port_ = ntohs(addr.sin_port);
            thread_ = std::thread([this] { serve(); });
        }
    }
    ~FakeKadNode() {
        stop_ = true;
        ::close(fd_);
        if (thread_.joinable()) {
            thread_.join();
        }
    }

    bool ready() const { return ready_; }
    uint16_t port() const { return port_; }
    const std::array<uint8_t, 16>& self_id() const { return self_id_; }

    /// 问候帧载荷（捕获面互斥量可变：客户端返回可能早于替身线程收尾）
    std::vector<uint8_t> hello_payload() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return hello_payload_;
    }
    std::vector<uint8_t> search_payload() const {
        std::lock_guard<std::mutex> lock(mutex_);
        return search_payload_;
    }

private:
    static void frame(std::vector<uint8_t>& out, uint8_t opcode,
                      const std::vector<uint8_t>& payload) {
        out.push_back(0xE4);
        out.push_back(opcode);
        out.insert(out.end(), payload.begin(), payload.end());
    }

    /// 应答节点自身的联系人条目（引导响应表内容）
    void append_contact(KadEnc& e) const {
        e.bytes(self_id_.data(), self_id_.size());
        e.u32(0x0100007Fu);  // 127.0.0.1（u32 点序）
        e.u16(port_);
        e.u16(port_);
        e.u8(0x08);
    }

    void serve() {
        uint8_t buf[2048];
        while (!stop_) {
            pollfd pfd{};
            pfd.fd = fd_;
            pfd.events = POLLIN;
            const int rc = ::poll(&pfd, 1, 100);
            if (rc <= 0 || !(pfd.revents & POLLIN)) {
                continue;
            }
            sockaddr_in from{};
            socklen_t flen = sizeof(from);
            const ssize_t n = ::recvfrom(fd_, buf, sizeof(buf), 0,
                                         reinterpret_cast<sockaddr*>(&from),
                                         &flen);
            if (n < 2 || buf[0] != 0xE4) {
                continue;
            }
            client_ = from;
            client_len_ = flen;
            const uint8_t opcode = buf[1];
            const uint8_t* payload = buf + 2;
            const size_t plen = static_cast<size_t>(n) - 2;
            {
                std::lock_guard<std::mutex> lock(mutex_);
                if (opcode == 0x11) {  // HELLO_REQ
                    hello_payload_.assign(payload, payload + plen);
                } else if (opcode == 0x34) {  // SEARCH_SOURCE_REQ
                    search_payload_.assign(payload, payload + plen);
                }
            }
            switch (opcode) {
                case 0x01:  // BOOTSTRAP_REQ → RES
                    if (mode_ == Mode::kDead) {
                        break;
                    }
                    reply_bootstrap();
                    break;
                case 0x11:  // HELLO_REQ → RES
                    if (mode_ == Mode::kDead) {
                        break;
                    }
                    reply_hello();
                    break;
                case 0x34:  // SEARCH_SOURCE_REQ → RES
                    reply_search();
                    break;
                default:
                    break;
            }
        }
    }

    void send_frame(const std::vector<uint8_t>& f) {
        ::sendto(fd_, f.data(), f.size(), 0,
                 reinterpret_cast<const sockaddr*>(&client_), client_len_);
    }

    void reply_bootstrap() {
        KadEnc e;
        e.bytes(self_id_.data(), self_id_.size());
        e.u16(port_);   // 本替身 TCP 端口（占位）
        e.u8(0x08);     // 应答节点 kad 版本
        e.u16(1);       // 联系人个数
        append_contact(e);
        std::vector<uint8_t> f;
        frame(f, 0x09, e.data());
        send_frame(f);
    }

    void reply_hello() {
        KadEnc e;
        e.bytes(self_id_.data(), self_id_.size());
        e.u16(port_);
        e.u8(0x08);
        e.u8(0);  // 无标签
        std::vector<uint8_t> f;
        frame(f, 0x19, e.data());
        send_frame(f);
    }

    void reply_search() {
        if (mode_ == Mode::kDead) {
            return;
        }
        KadEnc e;
        e.bytes(self_id_.data(), self_id_.size());  // 应答节点 KadID
        if (mode_ == Mode::kWrongTarget) {
            std::array<uint8_t, 16> other = file_hash_;
            other[0] = static_cast<uint8_t>(other[0] ^ 0xFF);
            e.kad_u128(other);
        } else {
            e.kad_u128(file_hash_);
        }
        if (mode_ == Mode::kNoSources) {
            e.u16(0);
        } else {
            e.u16(1);
            // 源 id（发布端 client hash；被测端按 IP/端口直连不读内容）
            e.bytes(self_id_.data(), self_id_.size());
            const uint32_t source_ip_wire = dotted_to_u32(source_ip_);
            if (mode_ == Mode::kFirewalledSource) {
                e.u8(5);  // SOURCETYPE/SOURCEIP/SOURCEPORT/SERVERIP/
                          // SERVERPORT
                e.kad_tag_u8(0xFF, 3);  // type 3 = buddy 中转
                e.kad_tag_u32(0xFE, source_ip_wire);
                e.kad_tag_u16(0xFD, source_tcp_port_);
                e.kad_tag_u32(0xFB, source_ip_wire);
                e.kad_tag_u16(0xFA, 9999);
            } else if (mode_ == Mode::kTagVariants) {
                e.u8(5);
                e.kad_tag_str(0x01, "payload.bin");  // FILENAME 噪声标签
                e.kad_tag_u64(0x02, 300000);         // FILESIZE u64 变体
                e.kad_tag_u8(0xFF, 1);               // SOURCETYPE
                e.kad_tag_u32(0xFE, source_ip_wire); // SOURCEIP
                e.kad_tag_u8(0xFD, 200);             // SOURCEPORT u8 变体
            } else {
                e.u8(4);
                e.kad_tag_u8(0xFF, 1);
                e.kad_tag_u32(0xFE, source_ip_wire);
                e.kad_tag_u16(0xFD, source_tcp_port_);
                e.kad_tag_u16(0xFC, source_udp_port_);
            }
        }
        std::vector<uint8_t> f;
        frame(f, 0x3B, e.data());
        send_frame(f);
    }

    Mode mode_;
    std::array<uint8_t, 16> file_hash_;
    std::array<uint8_t, 16> self_id_{};
    std::string source_ip_;
    uint16_t source_tcp_port_;
    uint16_t source_udp_port_;
    int fd_ = -1;
    uint16_t port_ = 0;
    bool ready_ = false;
    std::atomic<bool> stop_{false};
    std::thread thread_;
    mutable std::mutex mutex_;
    std::vector<uint8_t> hello_payload_;
    std::vector<uint8_t> search_payload_;
    sockaddr_in client_{};
    socklen_t client_len_ = 0;
};


TEST(Ed2kTransferSessionTest, NoSourceLinkDiscoversPeerThroughKad)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    FakeKadNode node(FakeKadNode::Mode::kServe, hash, "127.0.0.1",
                     peer.port());
    ASSERT_TRUE(node.ready());
    struct LocalKadGuard {
        ~LocalKadGuard() { ed2k_set_kad_node_list({}); }
    } guard;
    ed2k_set_kad_node_list({"127.0.0.1:" + std::to_string(node.port())});

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-kad-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(60)));
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();
    ASSERT_FALSE(peer.ranges_served().empty());

    std::ifstream file(output, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(have.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()));
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()));
    std::remove(output.c_str());
    std::remove((output + ".falcon.ed2k").c_str());
}

TEST(Ed2kTransferSessionTest, NoDiscoveryNodesFailsWithoutPublishingOutput)
{
    struct DiscoveryListsGuard {
        ~DiscoveryListsGuard() {
            ed2k_set_server_list({});
            ed2k_set_kad_node_list({});
        }
    } guard;
    ed2k_set_server_list({});
    ed2k_set_kad_node_list({});

    falcon::DownloadEngine engine;
    engine.register_handler(std::make_unique<ED2KHandler>());
    DownloadOptions options;
    options.output_directory = "/tmp";
    options.output_filename = "falcon-ed2k-session-no-discovery-" +
                              std::to_string(::getpid()) + ".bin";
    const std::string output = "/tmp/" + options.output_filename;
    std::remove(output.c_str());
    const std::string link =
        "ed2k://|file|missing.bin|300000|0123456789abcdef0123456789abcdef|/";
    const auto task = engine.add_task(link, options);
    ASSERT_NE(task, nullptr);
    ASSERT_TRUE(engine.start_task(task->id()));
    ASSERT_TRUE(task->wait_for(std::chrono::seconds(10)));
    EXPECT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("neither an eD2K server nor a Kad node"));
    EXPECT_FALSE(std::filesystem::exists(output));
    std::remove((output + ".falcon.tmp").c_str());
}

TEST(Ed2kServerDiscoveryChainTest, NoSourceLinkWithoutServerFails)
{
    ServerListGuard guard;
    ed2k_set_server_list({});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|gone.bin|1024|0123456789abcdef0123456789abcdef|/";
    auto task =
        std::make_shared<DownloadTask>(9100002u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-chain-fail-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(10000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("No source addresses available"))
        << task->error_message();
    std::remove(out.c_str());
}

/// 真节点会合走查（环境变量门控）：假服务器以真 amuled 节点地址应答
/// FoundSources，被测端从登录/查源一路走到真节点整档下载（真 eD2K 服务器
/// 公网存活面不稳，混合走查：应答面假、数据面真；假服务器由本测试自起
/// 环回实例，规格只描述节点侧）：
///   FALCON_ED2K_LIVE_SERVER="<hash_hex> <size> <peer_host> <peer_port>"
///   FALCON_ED2K_LIVE_OUT=<输出路径，可选>
///   FALCON_ED2K_LIVE_SRC=<源文件路径，可选取证字节比对>
TEST(Ed2kServerClientTest, LiveServerDiscoveryThenRealPeerDownload)
{
    const char* spec = std::getenv("FALCON_ED2K_LIVE_SERVER");
    if (spec == nullptr) {
        GTEST_SKIP() << "no live eD2K server configured";
    }
    std::string hash_hex;
    long long size = 0;
    std::string peer_host;
    int peer_port = 0;
    {
        std::istringstream is(spec);
        if (!(is >> hash_hex >> size >> peer_host >> peer_port) ||
            hash_hex.size() != 32) {
            GTEST_SKIP() << "bad FALCON_ED2K_LIVE_SERVER spec";
        }
    }
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(
            std::stoul(hash_hex.substr(i * 2, 2), nullptr, 16));
    }

    FakeServer server(FakeServer::Mode::kServe, hash,
                      {peer_host + ":" + std::to_string(peer_port)});
    ASSERT_TRUE(server.ready());

    Ed2kServerClientConfig config;
    config.io_timeout = std::chrono::milliseconds(10000);
    config.sources_wait = std::chrono::milliseconds(5000);
    const Ed2kServerQueryResult found = ed2k_find_sources(
        "127.0.0.1", server.port(), hash, static_cast<uint64_t>(size),
        config);
    ASSERT_TRUE(found.ok) << found.error;
    ASSERT_EQ(1u, found.sources.size());
    EXPECT_EQ(peer_host + ":" + std::to_string(peer_port), found.sources[0]);
    // kServe 应答附带的低 id 条目被丢弃计数（环回真源高 id 保留）
    EXPECT_EQ(1u, found.low_id_dropped);

    Ed2kPeerClientConfig peer_config;
    peer_config.io_timeout = std::chrono::milliseconds(10000);
    peer_config.slot_wait_timeout = std::chrono::milliseconds(60000);

    const char* out_path = std::getenv("FALCON_ED2K_LIVE_OUT");
    const std::string out =
        out_path != nullptr ? out_path : "/tmp/falcon-ed2k-live-srv.out";
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        peer_host, static_cast<uint16_t>(peer_port), hash,
        static_cast<uint64_t>(size),
        [&](uint64_t offset, const uint8_t* data, size_t len) {
            file.seekp(static_cast<std::streamoff>(offset));
            file.write(reinterpret_cast<const char*>(data),
                       static_cast<std::streamsize>(len));
            return file.good();
        }, {}, nullptr, peer_config);
    file.close();
    ASSERT_TRUE(result.ok) << result.error;

    const char* src_path = std::getenv("FALCON_ED2K_LIVE_SRC");
    if (src_path != nullptr) {
        std::ifstream src(src_path, std::ios::binary);
        std::vector<char> want(static_cast<size_t>(size));
        src.read(want.data(), size);
        std::ifstream got(out, std::ios::binary);
        std::vector<char> have(static_cast<size_t>(size));
        got.read(have.data(), size);
        ASSERT_EQ(0, std::memcmp(want.data(), have.data(),
                                 static_cast<size_t>(size)))
            << "downloaded bytes diverge from shared source";
    }
}

/// 进程级 Kad 节点表清退（同 ServerListGuard 惯例）
struct KadListGuard {
    ~KadListGuard() { ed2k_set_kad_node_list({}); }
};

TEST(Ed2kKadClientTest, BootstrapHelloSearchWireShapesAndSourceAnswer)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kServe, hash, "127.0.0.1", 4662,
                     4672);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(1000);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    ASSERT_EQ(1u, found.sources.size());
    EXPECT_EQ("127.0.0.1:4662", found.sources[0]);
    EXPECT_EQ(1u, found.bootstrap_contacts);
    EXPECT_EQ(8u, found.responder_version);
    EXPECT_EQ(1u, found.raw_hits);
    EXPECT_EQ(0u, found.unusable_dropped);
    ASSERT_EQ(1u, found.source_details.size());
    EXPECT_EQ(1, found.source_details[0].type);
    EXPECT_EQ(4672, found.source_details[0].udp_port);

    // 问候线形制：u128 本端 id + u16 TCP 端口 + u8 版本(2，明文路径) +
    // u8 标签数(0)
    const std::vector<uint8_t> hello = node.hello_payload();
    ASSERT_EQ(20u, hello.size());
    EXPECT_EQ(4662, le_u16(hello, 16));
    EXPECT_EQ(0x02, hello[18]);
    EXPECT_EQ(0x00, hello[19]);

    // 查源线形制：u128 目标（SetValueBE 块序）+ u16 起始位 + u64 大小
    const std::vector<uint8_t> search = node.search_payload();
    ASSERT_EQ(26u, search.size());
    for (int c = 0; c < 4; ++c) {
        const int off = 12 - 4 * c;
        const uint32_t word =
            (static_cast<uint32_t>(hash[off]) << 24) |
            (static_cast<uint32_t>(hash[off + 1]) << 16) |
            (static_cast<uint32_t>(hash[off + 2]) << 8) |
            static_cast<uint32_t>(hash[off + 3]);
        EXPECT_EQ(word, le_u32(search, static_cast<size_t>(c) * 4))
            << "target word " << c;
    }
    EXPECT_EQ(0, le_u16(search, 16));
    uint64_t size_on_wire = 0;
    for (int i = 7; i >= 0; --i) {
        size_on_wire =
            (size_on_wire << 8) | search[static_cast<size_t>(18) + i];
    }
    EXPECT_EQ(payload.size(), size_on_wire);
}

TEST(Ed2kKadClientTest, FirewalledSourceDropped)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kFirewalledSource, hash, "127.0.0.1",
                     4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    EXPECT_TRUE(found.sources.empty());
    EXPECT_EQ(1u, found.raw_hits);
    EXPECT_EQ(1u, found.unusable_dropped);
}

TEST(Ed2kKadClientTest, WrongTargetEntryFiltered)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kWrongTarget, hash, "127.0.0.1",
                     4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    EXPECT_TRUE(found.sources.empty());
    EXPECT_EQ(0u, found.raw_hits) << "foreign-target entry must not count";
}

TEST(Ed2kKadClientTest, ZeroCountAnswerYieldsOkWithoutSources)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kNoSources, hash, "127.0.0.1", 4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    EXPECT_TRUE(found.sources.empty());
    EXPECT_EQ(0u, found.raw_hits);
}

TEST(Ed2kKadClientTest, SilentNodeReportsBootstrapFailure)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kDead, hash, "127.0.0.1", 4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(1500);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_FALSE(found.ok);
    EXPECT_NE(std::string::npos,
              found.error.find("did not answer bootstrap"))
        << found.error;
}

TEST(Ed2kKadClientTest, TagTypeVariantsParsed)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kTagVariants, hash, "127.0.0.1",
                     4662);
    ASSERT_TRUE(node.ready());

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(2000);
    config.sources_wait = std::chrono::milliseconds(800);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        "127.0.0.1", node.port(), hash, payload.size(), config);
    ASSERT_TRUE(found.ok) << found.error;
    ASSERT_EQ(1u, found.sources.size());
    // SOURCEPORT 以 u8 变体应答（varint 自动缩型），字符串/大整型噪声
    // 标签同表共存
    EXPECT_EQ("127.0.0.1:200", found.sources[0]);
    EXPECT_EQ(1, found.source_details[0].type);
}

TEST(Ed2kKadClientTest, KadListRoundtrip)
{
    ed2k_set_kad_node_list({"127.0.0.1:4672", "10.1.2.3:14672"});
    const auto nodes = ed2k_kad_node_list();
    ASSERT_EQ(2u, nodes.size());
    EXPECT_EQ("127.0.0.1:4672", nodes[0]);
    EXPECT_EQ("10.1.2.3:14672", nodes[1]);
    ed2k_set_kad_node_list({});
    EXPECT_TRUE(ed2k_kad_node_list().empty());
}

TEST(Ed2kKadDiscoveryChainTest, KadSourceLinkCompletesViaKadDiscovery)
{
    const auto payload = pattern_payload(300000);
    const auto hash = md4(payload);
    FakePeer peer(FakePeer::Mode::kServe, hash, payload);
    ASSERT_TRUE(peer.ready());
    // Kad 应答里放一个 buddy 中转型源（须丢弃）+ 真源由 kServe 模式给
    // 出——这里复用 kServe 的单真源应答；发现面只把直连源交下载面
    FakeKadNode node(FakeKadNode::Mode::kServe, hash, "127.0.0.1",
                     peer.port());
    ASSERT_TRUE(node.ready());

    KadListGuard kad_guard;
    ed2k_set_kad_node_list({"127.0.0.1:" + std::to_string(node.port())});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|payload.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    auto task =
        std::make_shared<DownloadTask>(9101001u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-kad-chain-" + std::to_string(::getpid()) + ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(30000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Completed, task->status()) << task->error_message();

    std::ifstream file(out, std::ios::binary);
    std::vector<char> have(payload.size());
    file.read(have.data(), static_cast<std::streamsize>(payload.size()));
    ASSERT_EQ(payload.size(), static_cast<size_t>(file.gcount()))
        << "output file size mismatch";
    EXPECT_EQ(0, std::memcmp(have.data(), payload.data(), payload.size()))
        << "downloaded bytes diverged";
    std::remove(out.c_str());
}

TEST(Ed2kKadDiscoveryChainTest, KadNodeOnlyUnreachableFails)
{
    const auto payload = pattern_payload(1024);
    const auto hash = md4(payload);
    FakeKadNode node(FakeKadNode::Mode::kDead, hash, "127.0.0.1", 4662);
    ASSERT_TRUE(node.ready());

    KadListGuard kad_guard;
    ed2k_set_kad_node_list({"127.0.0.1:" + std::to_string(node.port())});

    ED2KHandler handler;
    const std::string link =
        "ed2k://|file|gone.bin|" + std::to_string(payload.size()) + "|" +
        to_hex(hash) + "|/";
    auto task =
        std::make_shared<DownloadTask>(9101002u, link, DownloadOptions{});
    const std::string out =
        "/tmp/falcon-ed2k-kad-chain-fail-" + std::to_string(::getpid()) +
        ".out";
    task->set_output_path(out);

    handler.download(task, nullptr);
    ASSERT_TRUE(wait_terminal(*task, std::chrono::milliseconds(10000)))
        << "task did not reach terminal state";
    ASSERT_EQ(TaskStatus::Failed, task->status());
    EXPECT_NE(std::string::npos,
              task->error_message().find("found no sources"))
        << task->error_message();
    EXPECT_NE(std::string::npos,
              task->error_message().find("did not answer bootstrap"))
        << task->error_message();
    std::remove(out.c_str());
}

/// 真节点 Kad 走查（环境变量门控）：向真 amuled 节点 Kad UDP 端口引导
/// + 问候 + 按哈希查源（真 KAD 线两侧），发现的源接真节点整档下载：
///   FALCON_ED2K_LIVE_KAD="<hash_hex> <size> <kad_host> <kad_port>"
///   FALCON_ED2K_LIVE_OUT=<输出路径，可选>
///   FALCON_ED2K_LIVE_SRC=<源文件路径，可选取证字节比对>
TEST(Ed2kKadClientTest, LiveKadDiscoveryThenRealPeerDownload)
{
    const char* spec = std::getenv("FALCON_ED2K_LIVE_KAD");
    if (spec == nullptr) {
        GTEST_SKIP() << "no live Kad node configured";
    }
    std::string hash_hex;
    long long size = 0;
    std::string kad_host;
    int kad_port = 0;
    {
        std::istringstream is(spec);
        if (!(is >> hash_hex >> size >> kad_host >> kad_port) ||
            hash_hex.size() != 32) {
            GTEST_SKIP() << "bad FALCON_ED2K_LIVE_KAD spec";
        }
    }
    std::array<uint8_t, 16> hash{};
    for (size_t i = 0; i < hash.size(); ++i) {
        hash[i] = static_cast<uint8_t>(
            std::stoul(hash_hex.substr(i * 2, 2), nullptr, 16));
    }

    Ed2kKadClientConfig config;
    config.reply_wait = std::chrono::milliseconds(4000);
    config.sources_wait = std::chrono::milliseconds(5000);
    const Ed2kKadQueryResult found = ed2k_kad_find_sources(
        kad_host, static_cast<uint16_t>(kad_port), hash,
        static_cast<uint64_t>(size), config);
    ASSERT_TRUE(found.ok) << found.error;
    std::printf("kad discovery: %zu direct sources, raw hits %u, dropped "
                "%u, bootstrap contacts %u, kad version %u\n",
                found.sources.size(), found.raw_hits,
                found.unusable_dropped, found.bootstrap_contacts,
                found.responder_version);
    for (const auto& source : found.sources) {
        std::printf("  source: %s\n", source.c_str());
    }
    ASSERT_FALSE(found.sources.empty()) << "kad node returned no sources";

    const size_t colon = found.sources[0].rfind(':');
    ASSERT_NE(std::string::npos, colon);
    const std::string peer_host = found.sources[0].substr(0, colon);
    const int peer_port = std::stoi(found.sources[0].substr(colon + 1));

    Ed2kPeerClientConfig peer_config;
    peer_config.io_timeout = std::chrono::milliseconds(10000);
    peer_config.slot_wait_timeout = std::chrono::milliseconds(60000);

    const char* out_path = std::getenv("FALCON_ED2K_LIVE_OUT");
    const std::string out =
        out_path != nullptr ? out_path : "/tmp/falcon-ed2k-live-kad.out";
    std::ofstream file(out, std::ios::binary | std::ios::trunc);
    const Ed2kPeerDownloadResult result = ed2k_download_from_peer(
        peer_host, static_cast<uint16_t>(peer_port), hash,
        static_cast<uint64_t>(size),
        [&](uint64_t offset, const uint8_t* data, size_t len) {
            file.seekp(static_cast<std::streamoff>(offset));
            file.write(reinterpret_cast<const char*>(data),
                       static_cast<std::streamsize>(len));
            return file.good();
        }, {}, nullptr, peer_config);
    file.close();
    ASSERT_TRUE(result.ok) << result.error;

    const char* src_path = std::getenv("FALCON_ED2K_LIVE_SRC");
    if (src_path != nullptr) {
        std::ifstream src(src_path, std::ios::binary);
        std::vector<char> want(static_cast<size_t>(size));
        src.read(want.data(), size);
        std::ifstream got(out, std::ios::binary);
        std::vector<char> have(static_cast<size_t>(size));
        got.read(have.data(), size);
        ASSERT_EQ(0, std::memcmp(want.data(), have.data(),
                                 static_cast<size_t>(size)))
            << "downloaded bytes diverge from shared source";
    }
}
