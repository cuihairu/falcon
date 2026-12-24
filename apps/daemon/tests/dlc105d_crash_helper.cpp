/**
 * @file dlc105d_crash_helper.cpp
 * @brief DLC-105d child fixture: _Exit hard-abort at two exact points in a real download
 *
 * before_publish: HTTP download finished and enters publish write barrier (before OutputCommitter rename) abort.
 * after_commit: OutputCommitter::commit has renamed the file into place, terminal event not yet emitted
 * aborting - task DB stays non-terminal Downloading and .falcon.commit intent remains.
 */

#include "storage/task_storage.hpp"
#include "storage/task_storage_listener.hpp"

#include <falcon/detail/injection.hpp>
#include <falcon/download_engine.hpp>
#include <falcon/download_task.hpp>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <string>

namespace falcon::protocols {
std::unique_ptr<IProtocolHandler> create_http_handler();
}

namespace {

std::string arg_value(int argc, char** argv, const std::string& key) {
    for (int i = 1; i + 1 < argc; ++i) {
        if (argv[i] == key) return argv[i + 1];
    }
    return {};
}

} // namespace

int main(int argc, char** argv) {
    const std::string mode = arg_value(argc, argv, "--mode");
    const std::string db_path = arg_value(argc, argv, "--task-db");
    const std::string out = arg_value(argc, argv, "--out");
    const std::string url = arg_value(argc, argv, "--url");
    const std::string sha = arg_value(argc, argv, "--sha");
    const auto total_bytes = std::stoull(arg_value(argc, argv, "--size"));
    if (mode.empty() || db_path.empty() || out.empty() || url.empty()) {
        std::cerr << "bad arguments\n";
        return 2;
    }

    falcon::daemon::TaskStorageConfig cfg;
    cfg.db_path = db_path;
    cfg.auto_create_tables = true;
    cfg.enable_wal_mode = true;
    falcon::daemon::TaskStorage storage(cfg);
    if (!storage.initialize()) {
        std::cerr << "storage init failed\n";
        return 3;
    }

    falcon::DownloadOptions options;
    options.output_directory = std::filesystem::path(out).parent_path().string();
    options.output_filename = std::filesystem::path(out).filename().string();
    options.max_connections = 1;
    options.resume_enabled = false;
    options.expected_sha256 = sha;
    options.overwrite_existing = true;

    falcon::DownloadEngine engine;
    engine.register_handler(falcon::protocols::create_http_handler());
    falcon::daemon::TaskStorageListener listener(&storage);
    engine.add_listener(&listener);

    auto task = engine.add_task(url, options);
    if (!task) return 4;
    task->set_output_path(out);

    falcon::daemon::TaskRecord rec;
    rec.id = task->id();
    rec.url = url;
    rec.output_path = out;
    rec.status = falcon::TaskStatus::Downloading;
    rec.total_bytes = total_bytes;
    rec.options = options;
    (void)storage.create_task(rec);

    falcon::detail::set_publish_test_callback(
        [mode](falcon::detail::PublishTestPoint point) {
            const bool hit =
                (mode == "before_publish" &&
                 point == falcon::detail::PublishTestPoint::BeforeBarrier) ||
                (mode == "after_commit" &&
                 point == falcon::detail::PublishTestPoint::AfterCommitBeforeTerminalEvent);
            if (hit) {
                std::cerr << "DLC105D_ABORT_AT " << static_cast<int>(point) << "\n";
                std::_Exit(137);
            }
        });

    engine.start_task(task->id());
    task->wait_for(std::chrono::seconds(60));
    engine.remove_listener(&listener);
    std::cerr << "helper reached end without hitting abort point (status="
              << static_cast<int>(task->status()) << ")\n";
    return 5;
}
