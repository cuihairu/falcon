// SDK-023: transfer/latency benchmark consumer built only against installed
// public SDK headers and Falcon::download. Performs one real HTTP transfer and
// writes measured elapsed time, bytes and throughput to a JSON report.
#include <falcon/download.hpp>
#include <falcon/exceptions.hpp>

#include <chrono>
#include <cstdint>
#include <fstream>
#include <iostream>
#include <string>

namespace {

std::string json_quote(const std::string& value) {
    std::string out = "\"";
    for (char c : value) {
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    out.push_back('"');
    return out;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc != 6) {
        std::cerr << "usage: sdk_transfer_bench <url> <output-dir> <output-name> "
                     "<expected-sha256> <report.json>\n";
        return 2;
    }
    const std::string url = argv[1];
    const std::string output_dir = argv[2];
    const std::string output_name = argv[3];
    const std::string expected_sha256 = argv[4];
    const std::string report_path = argv[5];

    try {
        auto engine = falcon::create_download_engine();
        if (!engine) return 1;
        falcon::DownloadOptions options;
        options.output_directory = output_dir;
        options.output_filename = output_name;
        options.max_connections = 1;
        options.overwrite_existing = true;
        options.resume_enabled = false;
        options.pull_multi_source = false;
        options.expected_sha256 = expected_sha256;
        options.max_retries = 0;

        const auto started = std::chrono::steady_clock::now();
        const auto task = engine->add_task(url, options);
        if (!task || !engine->start_task(task->id())) {
            std::cerr << "failed to start benchmark transfer\n";
            return 3;
        }
        if (!task->wait_for(std::chrono::seconds(120))) {
            std::cerr << "benchmark transfer timed out\n";
            return 4;
        }
        const auto elapsed_ms = std::chrono::duration<double, std::milli>(
            std::chrono::steady_clock::now() - started).count();
        const auto status = task->status();
        const std::uint64_t bytes = task->downloaded_bytes();
        const double throughput_mbps = elapsed_ms > 0
            ? (static_cast<double>(bytes) / (1024.0 * 1024.0)) / (elapsed_ms / 1000.0)
            : 0.0;

        std::ofstream report(report_path, std::ios::binary | std::ios::trunc);
        if (!report) return 5;
        report << "{\"status\":" << json_quote(falcon::to_string(status)) << ","
               << "\"status_code\":" << static_cast<int>(status) << ","
               << "\"elapsed_ms\":" << elapsed_ms << ","
               << "\"bytes\":" << bytes << ","
               << "\"throughput_mbps\":" << throughput_mbps << ","
               << "\"error\":" << json_quote(task->error_message()) << "}\n";
        report.flush();
        if (!report) return 5;
        if (status != falcon::TaskStatus::Completed) {
            std::cerr << "benchmark transfer failed: " << task->error_message() << "\n";
            return 6;
        }
        std::cout << "SDK-023 transfer bytes=" << bytes
                  << " throughput_mbps=" << throughput_mbps << "\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "SDK-023 benchmark exception: " << e.what() << "\n";
        return 7;
    }
}
