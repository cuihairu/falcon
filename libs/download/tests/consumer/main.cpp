#include <falcon/download.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>
#include <system_error>

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: falcon_download_consumer <url> <output-dir> <expected-body>\n";
        return 2;
    }

    try {
        const auto output_dir = std::filesystem::path(argv[2]);
        const auto output_path = output_dir / "result.bin";
        std::filesystem::create_directories(output_dir);
        std::error_code ec;
        std::filesystem::remove(output_path, ec);
        if (ec) {
            std::cerr << "could not clear prior test output: " << ec.message() << '\n';
            return 3;
        }

        falcon::DownloadOptions options;
        options.output_directory = output_dir.string();
        options.output_filename = "result.bin";
        options.resume_enabled = false;

        falcon::EngineConfig config;
        config.max_concurrent_tasks = 2;
        config.max_active_data_flows = 8;
        auto engine = falcon::create_download_engine(config);
        if (engine->config().max_concurrent_tasks != 2) return 3;
        if (!engine->is_url_supported(argv[1])) {
            std::cerr << "default download engine does not support URL: " << argv[1] << '\n';
            return 4;
        }
        auto task = engine->add_task(argv[1], options);
        if (!task || !engine->start_task(task->id()) ||
            !task->wait_for(std::chrono::seconds(20))) {
            std::cerr << "download did not complete\n";
            return 5;
        }
        if (task->status() != falcon::TaskStatus::Completed) {
            std::cerr << "download failed: " << task->error_message() << '\n';
            return 6;
        }

        std::ifstream input(output_path, std::ios::binary);
        const std::string actual(std::istreambuf_iterator<char>(input), {});
        if (actual != argv[3]) {
            std::cerr << "downloaded output differs from the expected body\n";
            return 7;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "consumer error: " << error.what() << '\n';
        return 8;
    }
}
