// DLC-082：桌面应用端切换验收。直接调用桌面进程内下载后端，
// 经真实 HTTP 下载固定文件并按 SHA-256 校验输出；不启动账号或发现服务。
#include <services/download_backend.hpp>

#include <falcon/protocols/file_hash.hpp>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <string>
#include <thread>

int main(int argc, char** argv) {
    if (argc != 4 && argc != 5) {
        std::cerr << "usage: falcon_desktop_app_switch_consumer <url> <output-dir> <sha256> [resume]\n";
        return 2;
    }
    const bool resume = argc == 5 && std::string(argv[4]) == "resume";

    const std::string url = argv[1];
    const std::filesystem::path output_dir = argv[2];
    const std::string expected_sha256 = argv[3];
    std::filesystem::create_directories(output_dir);

    falcon::DownloadOptions options;
    options.output_directory = output_dir.string();
    options.output_filename = "fixture.bin";
    options.resume_enabled = resume;
    options.max_connections = 1;
    options.pull_multi_source = false;
    options.expected_sha256 = expected_sha256;

    auto backend = falcon::desktop::make_inprocess_backend();
    if (!backend) return 3;
    const auto added = backend->add_task(url, options, true);
    if (!added.ok) {
        std::cerr << "desktop backend rejected task: " << added.error << '\n';
        return 4;
    }

    bool completed = false;
    for (int attempt = 0; attempt < 5000 && !completed; ++attempt) {
        for (const auto& snapshot : backend->fetch_tasks()) {
            if (snapshot.id != added.id) continue;
            if (snapshot.status == falcon::TaskStatus::Failed) {
                std::cerr << "desktop download failed: " << snapshot.error_message << '\n';
                return 5;
            }
            if (snapshot.status == falcon::TaskStatus::Completed) {
                completed = true;
                if (!snapshot.verification.has_value()
                    || snapshot.verification->status
                           != falcon::daemon::rpc::TaskSnapshot::VerificationSnapshot::Status::Passed) {
                    std::cerr << "desktop verification did not pass\n";
                    return 6;
                }
                break;
            }
        }
        if (!completed) std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (!completed) {
        std::cerr << "desktop download did not finish\n";
        return 7;
    }

    const auto actual = falcon::FileHasher::calculate(
        (output_dir / "fixture.bin").string(), falcon::HashAlgorithm::SHA256);
    if (actual != expected_sha256) {
        std::cerr << "desktop output SHA-256 differs from fixture\n";
        return 8;
    }
    return 0;
}
