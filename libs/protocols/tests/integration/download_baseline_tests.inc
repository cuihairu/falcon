namespace {

std::string sha256_hex(const std::vector<std::uint8_t>& bytes) {
#ifdef FALCON_ENABLE_OPENSSL
    EVP_MD_CTX* context = EVP_MD_CTX_new();
    if (!context) return {};
    unsigned char digest[EVP_MAX_MD_SIZE]{};
    unsigned int digest_size = 0;
    const bool ok = EVP_DigestInit_ex(context, EVP_sha256(), nullptr) == 1 &&
        EVP_DigestUpdate(context, bytes.data(), bytes.size()) == 1 &&
        EVP_DigestFinal_ex(context, digest, &digest_size) == 1;
    EVP_MD_CTX_free(context);
    if (!ok) return {};
    static constexpr char hex[] = "0123456789abcdef";
    std::string out;
    out.reserve(digest_size * 2);
    for (unsigned int i = 0; i < digest_size; ++i) {
        out.push_back(hex[digest[i] >> 4]);
        out.push_back(hex[digest[i] & 0x0f]);
    }
    return out;
#else
    (void)bytes;
    return {};
#endif
}

struct DownloadBaselineRow {
    std::string path;
    std::string egress_mode;
    std::size_t repetition = 0;
    std::size_t payload_bytes = 0;
    std::size_t connections = 0;
    std::size_t minimum_segment_size = 0;
    bool multi_source = false;
    std::int64_t elapsed_ms = 0;
    std::string expected_sha256;
    std::string output_sha256;
    std::size_t requests = 0;
    std::size_t request_body_bytes = 0;
    std::size_t primary_bytes = 0;
    std::size_t mirror_bytes = 0;
    bool succeeded = false;
    std::string error;
};

struct ScopedBaselineDirectory {
    std::filesystem::path path = std::filesystem::temp_directory_path() /
        ("fdb-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    ScopedBaselineDirectory() { std::filesystem::create_directories(path); }
    ~ScopedBaselineDirectory() {
        std::error_code error;
        std::filesystem::remove_all(path, error);
    }
};

bool run_download_baseline(const std::string& label,
                           const DownloadOptions& options,
                           const std::vector<std::uint8_t>& payload,
                           const std::string& expected_hash,
                           const std::filesystem::path& output_dir,
                           LocalHttpServer& primary,
                           LocalHttpServer& mirror,
                           const std::string& primary_path,
                           DownloadBaselineRow& row,
                           std::string& error) {
    row.path = label;
    row.payload_bytes = payload.size();
    const auto request_start = primary.request_count() + mirror.request_count();
    const auto primary_start = primary.body_bytes_sent();
    const auto mirror_start = mirror.body_bytes_sent();
    const auto start = std::chrono::steady_clock::now();

    auto capture_traffic = [&] {
        row.requests = primary.request_count() + mirror.request_count() - request_start;
        row.primary_bytes = primary.body_bytes_sent() - primary_start;
        row.mirror_bytes = mirror.body_bytes_sent() - mirror_start;
        row.request_body_bytes = row.primary_bytes + row.mirror_bytes;
    };

    row.connections = options.max_connections;
    row.minimum_segment_size = options.min_segment_size;
    row.multi_source = options.pull_multi_source;
    row.expected_sha256 = expected_hash;
    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());
    DownloadOptions task_options = options;
    task_options.expected_sha256 = expected_hash;
    task_options.output_directory = output_dir.string();
    task_options.output_filename = label + ".bin";
    auto task = engine.add_task(primary.base_url() + primary_path, task_options);
    if (!task) {
        error = label + ": engine rejected source URL";
        row.error = error;
        row.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        capture_traffic();
        return false;
    }
    FileInfo file_info = task->file_info();
    file_info.expected_sha256 = expected_hash;
    task->set_file_info(file_info);

    if (!engine.start_task(task->id()) ||
        !task->wait_for(std::chrono::minutes(2))) {
        error = label + ": task did not finish";
        row.error = error;
        row.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start).count();
        capture_traffic();
        return false;
    }
    row.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
    capture_traffic();
    if (task->status() != TaskStatus::Completed) {
        error = label + ": download failed: " + task->error_message();
        row.error = error;
        return false;
    }

    std::ifstream input(task->output_path(), std::ios::binary);
    std::vector<std::uint8_t> output((std::istreambuf_iterator<char>(input)),
                                     std::istreambuf_iterator<char>());
    row.output_sha256 = sha256_hex(output);
    if (output != payload || row.output_sha256 != expected_hash) {
        error = label + ": output bytes or SHA-256 differ from the fixed source";
        row.error = error;
        return false;
    }
    row.succeeded = true;
    return true;
}

bool run_provider_contract_download(const std::string& url,
                                   const DownloadOptions& options,
                                   const std::vector<std::uint8_t>& payload,
                                   const std::string& expected_hash,
                                   const std::filesystem::path& output_dir,
                                   std::string& error) {
    DownloadEngine engine;
    engine.register_handler(protocols::create_http_handler());
    DownloadOptions task_options = options;
    task_options.output_directory = output_dir.string();
    task_options.output_filename = "provider-contract.bin";
    // The native TransferSession path carries the caller digest in options
    // (DLC-058a); the FileInfo assignment below keeps the legacy path too.
    task_options.expected_sha256 = expected_hash;
    auto task = engine.add_task(url, task_options);
    if (!task) {
        error = "engine rejected provider contract source URL";
        return false;
    }
    FileInfo info = task->file_info();
    info.expected_sha256 = expected_hash;
    task->set_file_info(info);
    if (!engine.start_task(task->id()) || !task->wait_for(std::chrono::seconds(30))) {
        error = "provider contract task did not finish";
        return false;
    }
    if (task->status() != TaskStatus::Completed) {
        error = "provider contract download failed: " + task->error_message();
        return false;
    }
    std::ifstream input(task->output_path(), std::ios::binary);
    std::vector<std::uint8_t> output((std::istreambuf_iterator<char>(input)),
                                     std::istreambuf_iterator<char>());
    if (output != payload || sha256_hex(output) != expected_hash) {
        error = "provider contract output differs from the expected bytes";
        return false;
    }
    return true;
}

} // namespace

TEST(DownloadBaselineTest, RecordsSinglePickOneAndShardedPathsAcrossEgressModes) {
#ifndef FALCON_ENABLE_OPENSSL
    GTEST_SKIP() << "Baseline integrity comparison requires OpenSSL SHA-256";
#else
    if (!env_truthy("FALCON_RUN_DOWNLOAD_BENCHMARK")) {
        GTEST_SKIP() << "Set FALCON_RUN_DOWNLOAD_BENCHMARK=1 to run the timed baseline";
    }
    constexpr std::size_t payload_size = 64 * 1024 * 1024 + 137;
    constexpr std::size_t pick_one_payload_size = 4 * 1024 * 1024 + 137;
    constexpr std::size_t egress_bytes_per_second = 16 * 1024 * 1024;
    constexpr std::size_t repetitions = 3;
    std::vector<std::uint8_t> payload(payload_size);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31 + 17) % 251);
    }
    const auto expected_hash = sha256_hex(payload);
    ASSERT_EQ(expected_hash.size(), 64U);
    std::vector<std::uint8_t> pick_one_payload(pick_one_payload_size);
    for (std::size_t i = 0; i < pick_one_payload.size(); ++i) {
        pick_one_payload[i] = static_cast<std::uint8_t>((i * 19 + 7) % 239);
    }
    const auto pick_one_hash = sha256_hex(pick_one_payload);
    ASSERT_EQ(pick_one_hash.size(), 64U);
    ScopedBaselineDirectory output_dir;

    std::vector<DownloadBaselineRow> rows;
    DownloadOptions single;
    single.max_connections = 1;
    DownloadOptions segmented = single;
    segmented.max_connections = 4;
    DownloadOptions multi = segmented;
    multi.pull_multi_source = true;
    single.timeout_seconds = 30;
    single.min_segment_size = 2 * 1024 * 1024;
    segmented = single;
    segmented.max_connections = 4;
    multi = segmented;
    multi.pull_multi_source = true;

    std::vector<std::string> failures;
    for (const auto& egress_mode : {std::string("shared"), std::string("independent")}) {
        LocalHttpServer primary;
        LocalHttpServer mirror;
        primary.add_file("/file.bin", payload, "application/octet-stream");
        mirror.add_file("/mirror.bin", payload, "application/octet-stream");
        primary.add_file("/small.bin", pick_one_payload, "application/octet-stream");
        mirror.add_file("/small-mirror.bin", pick_one_payload,
                        "application/octet-stream");
        if (egress_mode == "shared") {
            auto shared_egress = std::make_shared<TestEgressLimiter>(
                egress_bytes_per_second);
            primary.set_egress_limiter(shared_egress);
            mirror.set_egress_limiter(shared_egress);
        } else {
            primary.set_egress_limiter(std::make_shared<TestEgressLimiter>(
                egress_bytes_per_second));
            mirror.set_egress_limiter(std::make_shared<TestEgressLimiter>(
                egress_bytes_per_second));
        }
        ASSERT_TRUE(primary.start());
        ASSERT_TRUE(mirror.start());

        for (std::size_t repetition = 1; repetition <= repetitions; ++repetition) {
            const std::array<std::pair<std::string, DownloadOptions>, 3> cases = {{
                {"single_connection_64m", single},
                {"single_source_segmented_64m", segmented},
                {"multi_source_sharded_64m", multi},
            }};
            for (const auto& test_case : cases) {
                DownloadBaselineRow row;
                row.egress_mode = egress_mode;
                row.repetition = repetition;
                const auto label = egress_mode + "_" + test_case.first + "_" +
                                   std::to_string(repetition);
                std::string error;
                if (test_case.second.pull_multi_source) {
                    falcon::protocols::set_pull_source_provider(
                        [&](const std::string& hash) {
                            return hash == expected_hash
                                ? std::vector<std::string>{mirror.base_url() + "/mirror.bin"}
                                : std::vector<std::string>{};
                        });
                }
                const bool success = run_download_baseline(label, test_case.second,
                    payload, expected_hash, output_dir.path, primary, mirror,
                    "/file.bin", row, error);
                falcon::protocols::set_pull_source_provider({});
                row.path = test_case.first;
                rows.push_back(row);
                if (!success) failures.push_back(error);
            }

            DownloadOptions small_single = single;
            DownloadOptions small_segmented = segmented;
            DownloadOptions small_pick_one = single;
            small_pick_one.pull_multi_source = true;
            const std::array<std::pair<std::string, DownloadOptions>, 3> small_cases = {{
                {"single_connection_4m", small_single},
                {"single_source_segmented_4m", small_segmented},
                {"multi_source_pick_one_4m", small_pick_one},
            }};
            for (const auto& test_case : small_cases) {
                DownloadBaselineRow row;
                row.egress_mode = egress_mode;
                row.repetition = repetition;
                const auto label = egress_mode + "_" + test_case.first + "_" +
                                   std::to_string(repetition);
                std::string error;
                if (test_case.second.pull_multi_source) {
                    falcon::protocols::set_pull_source_provider(
                        [&](const std::string& hash) {
                            return hash == pick_one_hash
                                ? std::vector<std::string>{mirror.base_url() + "/small-mirror.bin"}
                                : std::vector<std::string>{};
                        });
                }
                const bool success = run_download_baseline(label, test_case.second,
                    pick_one_payload, pick_one_hash, output_dir.path, primary, mirror,
                    "/small.bin", row, error);
                falcon::protocols::set_pull_source_provider({});
                row.path = test_case.first;
                rows.push_back(row);
                if (!success) failures.push_back(error);
            }
        }
        primary.stop();
        mirror.stop();
    }

    const auto report = std::filesystem::current_path() /
                        "docs" / "performance" / "download-baseline-2026-12.csv";
    std::filesystem::create_directories(report.parent_path());
    std::ofstream output(report, std::ios::trunc);
    ASSERT_TRUE(output.is_open()) << "cannot write baseline artifact: " << report.string();
    output << "record_type,egress_mode,path,repetition,payload_bytes,max_connections,min_segment_size,"
              "pull_multi_source,elapsed_ms,success,extra_bytes,expected_sha256,"
              "output_sha256,requests,request_body_bytes,primary_bytes,mirror_bytes,"
              "median_ms,p95_ms,mean_extra_bytes,failure_rate\n";
    for (const auto& row : rows) {
        const auto extra_bytes = row.request_body_bytes > row.payload_bytes
            ? row.request_body_bytes - row.payload_bytes : 0;
        output << "sample," << row.egress_mode << ',' << row.path << ','
               << row.repetition << ',' << row.payload_bytes << ',' << row.connections << ','
               << row.minimum_segment_size << ',' << (row.multi_source ? "true" : "false")
               << ',' << row.elapsed_ms << ',' << (row.succeeded ? "true" : "false")
               << ',' << extra_bytes << ',' << row.expected_sha256 << ','
               << row.output_sha256 << ',' << row.requests << ','
               << row.request_body_bytes << ',' << row.primary_bytes << ','
               << row.mirror_bytes << ",,,,\n";
    }

    for (const auto& egress_mode : {std::string("shared"), std::string("independent")}) {
        for (const auto& path : {std::string("single_connection_64m"),
                                 std::string("single_source_segmented_64m"),
                                 std::string("multi_source_sharded_64m"),
                                 std::string("single_connection_4m"),
                                 std::string("single_source_segmented_4m"),
                                 std::string("multi_source_pick_one_4m")}) {
            std::vector<std::int64_t> elapsed;
            std::size_t failed = 0;
            std::size_t extra_total = 0;
            std::size_t samples = 0;
            std::size_t payload_bytes = 0;
            std::string group_hash;
            for (const auto& row : rows) {
                if (row.egress_mode != egress_mode || row.path != path) continue;
                ++samples;
                payload_bytes = row.payload_bytes;
                group_hash = row.expected_sha256;
                if (row.succeeded) elapsed.push_back(row.elapsed_ms);
                else ++failed;
                const auto extra = row.request_body_bytes > row.payload_bytes
                    ? row.request_body_bytes - row.payload_bytes : 0;
                extra_total += extra;
            }
            std::sort(elapsed.begin(), elapsed.end());
            const auto median = elapsed.empty() ? 0 : elapsed[elapsed.size() / 2];
            const auto p95_index = elapsed.empty() ? 0 :
                std::min(elapsed.size() - 1,
                    static_cast<std::size_t>(std::ceil(0.95 * elapsed.size())) - 1);
            const auto p95 = elapsed.empty() ? 0 : elapsed[p95_index];
            const auto mean_extra = samples == 0 ? 0 : extra_total / samples;
            const double failure_rate = samples == 0 ? 0.0 :
                static_cast<double>(failed) / samples;
            output << "summary," << egress_mode << ',' << path << ",0,"
                   << payload_bytes << ",0,0,false,0,"
                   << (failed == 0 ? "true" : "false") << ",0," << group_hash
                   << ",,0,0,0,0," << median << ',' << p95 << ',' << mean_extra
                   << ',' << failure_rate << '\n';
        }
    }
    output.close();
    std::cout << "HTTP download baseline saved to " << report.string()
              << " (" << rows.size() << " samples, rate="
              << egress_bytes_per_second << " B/s)\n";
    EXPECT_TRUE(failures.empty()) << (failures.empty() ? std::string{} : failures.front());
#endif
}

TEST(SourceProviderContractTest, DiscoveryTimeoutFallsBackToTaskUrl) {
#ifndef FALCON_ENABLE_OPENSSL
    GTEST_SKIP() << "Provider fallback test requires SHA-256 integrity verification";
#else
    const std::vector<std::uint8_t> payload{'f', 'a', 'l', 'l', 'b', 'a', 'c', 'k'};
    const auto expected_hash = sha256_hex(payload);
    ScopedBaselineDirectory output_dir;
    LocalHttpServer origin;
    origin.add_file("/file.bin", payload, "application/octet-stream");
    ASSERT_TRUE(origin.start());

    DownloadOptions options;
    options.pull_multi_source = true;
    options.timeout_seconds = 5;
    falcon::protocols::set_pull_source_provider(
        [](const std::string&) -> std::vector<std::string> {
            throw std::runtime_error("simulated source discovery timeout");
        });
    std::string error;
    const bool ok = run_provider_contract_download(
        origin.base_url() + "/file.bin", options, payload, expected_hash,
        output_dir.path, error);
    falcon::protocols::set_pull_source_provider({});
    ASSERT_TRUE(ok) << error;
    EXPECT_GT(origin.request_count(), 0U);
#endif
}

TEST(SourceProviderContractTest, PrivateTaskHeadersNeverReachDiscoveredMirror) {
#ifndef FALCON_ENABLE_OPENSSL
    GTEST_SKIP() << "Provider privacy test requires SHA-256 integrity verification";
#else
    // Above the default 1 MiB shard threshold so the multi-source plan is
    // actually engaged and the discovered mirror receives requests; a tiny
    // 7-byte payload legitimately stays on the single-origin path, which
    // would make this privacy assertion vacuous.
    std::vector<std::uint8_t> payload(2 * 1024 * 1024 + 7);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>((i * 31 + 7) % 251);
    }
    const auto expected_hash = sha256_hex(payload);
    ScopedBaselineDirectory output_dir;
    LocalHttpServer origin;
    LocalHttpServer mirror;
    origin.add_file("/file.bin", payload, "application/octet-stream");
    mirror.add_file("/mirror.bin", payload, "application/octet-stream");
    ASSERT_TRUE(origin.start());
    ASSERT_TRUE(mirror.start());

    DownloadOptions options;
    options.pull_multi_source = true;
    options.timeout_seconds = 5;
    options.headers["Authorization"] = "Bearer private-origin-token";
    options.headers["Cookie"] = "session=private-origin-cookie";
    options.headers["X-Private-Token"] = "private-origin-header";
    int discovery_calls = 0;
    falcon::protocols::set_pull_source_provider(
        [&](const std::string& hash) {
            ++discovery_calls;
            EXPECT_EQ(hash, expected_hash);
            return std::vector<std::string>{mirror.base_url() + "/mirror.bin"};
        });
    std::string error;
    const bool ok = run_provider_contract_download(
        origin.base_url() + "/file.bin", options, payload, expected_hash,
        output_dir.path, error);
    falcon::protocols::set_pull_source_provider({});
    ASSERT_TRUE(ok) << error;
    EXPECT_EQ(discovery_calls, 1) << "discovery must see the caller digest";

    const auto mirror_headers = mirror.received_headers();
    ASSERT_FALSE(mirror_headers.empty());  // probe reaches every candidate
    for (const auto& headers : mirror_headers) {
        EXPECT_EQ(headers.count("authorization"), 0U);
        EXPECT_EQ(headers.count("cookie"), 0U);
        EXPECT_EQ(headers.count("x-private-token"), 0U);
    }
#endif
}
