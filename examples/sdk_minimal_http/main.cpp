// MOB-001: minimal standalone consumer of the Falcon download SDK.
// Only includes installed public headers and links Falcon::download; exercises
// engine creation, protocol availability, pending task creation and discard
// without starting any network transfer or requiring Daemon/Qt/device services.
#include <falcon/download.hpp>

#include <chrono>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

int main()
{
    try {
        auto engine = falcon::create_download_engine();
        if (!engine) {
            std::cerr << "create_download_engine returned null\n";
            return 1;
        }
        const auto protocols = engine->get_supported_protocols();
        bool http_found = false;
        for (const auto& name : protocols) {
            if (name == "http") http_found = true;
        }
        if (!http_found || !engine->is_url_supported("http://127.0.0.1:1/sdk-minimal-http.bin")
            || !engine->is_url_supported("https://127.0.0.1:1/sdk-minimal-http.bin")) {
            std::cerr << "minimal HTTP/HTTPS support missing\n";
            return 2;
        }

        falcon::DownloadOptions options;
        options.output_directory = ".";
        options.output_filename = "sdk-minimal-http.bin";
        const auto task = engine->add_task("http://127.0.0.1:1/sdk-minimal-http.bin", options);
        if (!task || engine->get_total_task_count() != 1) {
            std::cerr << "failed to create pending HTTP task\n";
            return 3;
        }
        if (!engine->discard_unstarted_task(task->id())
            || engine->get_total_task_count() != 0) {
            std::cerr << "failed to discard unstarted HTTP task\n";
            return 4;
        }
        const auto unwinding = engine->drain_for_shutdown(std::chrono::milliseconds(100));
        if (!unwinding.empty()) {
            std::cerr << "unexpected active tasks during shutdown\n";
            return 6;
        }
        std::cout << "MOB-001 SDK minimal consumer OK; protocols=" << protocols.size() << '\n';
        return 0;
    } catch (const std::exception& e) {
        std::cerr << "SDK minimal consumer exception: " << e.what() << '\n';
        return 5;
    }
}
