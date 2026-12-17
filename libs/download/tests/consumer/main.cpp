#include <falcon/download.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

int main(int argc, char** argv) {
    if (argc != 4) {
        std::cerr << "usage: falcon_download_consumer <url> <output-dir> <expected-body>\n";
        return 2;
    }

    falcon::DownloadOptions options;
    options.output_directory = argv[2];
    options.output_filename = "result.bin";
    options.resume_enabled = false;

    auto engine = falcon::create_download_engine();
    if (!engine->is_url_supported(argv[1])) {
        std::cerr << "default download engine does not support URL: " << argv[1] << '\n';
        return 3;
    }
    auto task = engine->add_task(argv[1], options);
    if (!task || !engine->start_task(task->id()) ||
        !task->wait_for(std::chrono::seconds(20))) {
        std::cerr << "download did not complete\n";
        return 4;
    }
    if (task->status() != falcon::TaskStatus::Completed) {
        std::cerr << "download failed: " << task->error_message() << '\n';
        return 5;
    }

    std::ifstream input(std::filesystem::path(argv[2]) / "result.bin",
                        std::ios::binary);
    const std::string actual(std::istreambuf_iterator<char>(input), {});
    if (actual != argv[3]) {
        std::cerr << "downloaded output differs from the expected body\n";
        return 6;
    }
    return 0;
}
