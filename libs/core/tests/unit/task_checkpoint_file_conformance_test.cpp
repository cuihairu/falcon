#include "task_checkpoint_conformance.hpp"

#include <falcon/download_task.hpp>
#include <falcon/task_manager.hpp>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <string>

namespace {

std::filesystem::path checkpoint_temp_file(const std::string& tag) {
    static std::uint64_t counter = 0;
    const auto now = static_cast<unsigned long long>(
        std::chrono::steady_clock::now().time_since_epoch().count());
    return std::filesystem::temp_directory_path() /
           ("falcon_checkpoint_" + tag + "_" + std::to_string(now) + "_" +
            std::to_string(++counter));
}

std::string quoted(const std::string& value) {
    std::ostringstream out;
    out << std::quoted(value);
    return out.str();
}

class FileCheckpointMedium final : public falcon::test::CheckpointMedium {
public:
    FileCheckpointMedium() : path_(checkpoint_temp_file("file")) {}

    ~FileCheckpointMedium() override {
        std::error_code ec;
        std::filesystem::remove(path_, ec);
    }

    int legacy_version() const override { return 1; }
    falcon::TaskStatus legacy_active_status_after_restore() const override {
        return falcon::TaskStatus::Paused;
    }

    bool write_legacy(int version,
                      const std::vector<falcon::test::CheckpointSample>& records) override {
        std::ofstream file(path_, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) return false;
        file << "falcon_task_state " << version << "\n";
        for (const auto& row : records) {
            file << "task " << row.id << " " << static_cast<int>(row.status) << " "
                 << row.downloaded_bytes << " " << row.total_bytes << " " << row.speed << " "
                 << quoted(row.url) << " " << quoted(row.output_path) << " "
                 << quoted(row.error_message) << " ";
            // Baseline (v1) options: no priority, auto-rename, conditional-GET
            // or client certificate tail fields.
            file << "4 30 3 1 " << quoted("") << " " << quoted("") << " "
                 << 0 << " " << 1 << " "
                 << quoted("") << " " << quoted("") << " " << quoted("")
                 << " " << quoted("") << " " << quoted("") << " "
                 << 1 << " "
                 << quoted("") << " " << quoted("") << " " << quoted("") << " "
                 << 1048576 << " " << 1 << " " << 500 << " " << 1 << " " << 0 << " "
                 << 0 << "\n";
        }
        return static_cast<bool>(file);
    }

    bool write_current(
        const std::vector<falcon::test::CheckpointSample>& records) override {
        std::ofstream file(path_, std::ios::binary | std::ios::trunc);
        if (!file.is_open()) return false;
        file << "falcon_task_state 5 " << falcon::kTaskCheckpointVersion << "\n";
        for (const auto& row : records) {
            file << "task " << row.id << " " << static_cast<int>(row.status) << " "
                 << row.downloaded_bytes << " " << row.total_bytes << " " << row.speed << " "
                 << static_cast<int>(row.priority) << " "
                 << quoted(row.url) << " " << quoted(row.output_path) << " "
                 << quoted(row.error_message) << " ";
            file << "4 30 3 1 " << quoted("") << " " << quoted("") << " "
                 << 0 << " " << 1 << " "
                 << quoted("") << " " << quoted("") << " " << quoted("")
                 << " " << quoted("") << " " << quoted("") << " "
                 << 1 << " "
                 << quoted("") << " " << quoted("") << " " << quoted("") << " "
                 << 1048576 << " " << 1 << " " << 500 << " " << 1 << " " << 0 << " "
                 << 0 << " "
                 << 0 << " "
                 << quoted("") << " " << quoted("") << " "
                 << 0 << "\n";
        }
        return static_cast<bool>(file);
    }

    bool corrupt_middle_record() override {
        std::ifstream in(path_);
        if (!in.is_open()) return false;
        std::vector<std::string> lines;
        std::string line;
        while (std::getline(in, line)) lines.push_back(line);
        in.close();

        bool found = false;
        for (auto& entry : lines) {
            if (entry.rfind("task 2 ", 0) == 0) {
                entry = "task 2 999 broken";
                found = true;
            }
        }
        if (!found) return false;
        std::ofstream out(path_, std::ios::binary | std::ios::trunc);
        for (const auto& entry : lines) out << entry << "\n";
        return static_cast<bool>(out);
    }

    std::vector<falcon::test::CheckpointSample> load() override {
        falcon::TaskManagerConfig cfg;
        cfg.auto_save_state = false;
        cfg.cleanup_interval = std::chrono::seconds(0);
        falcon::TaskManager manager(cfg, nullptr);
        if (!manager.load_state(path_.string())) return {};

        std::vector<falcon::test::CheckpointSample> out;
        for (const auto& task : manager.get_all_tasks()) {
            out.push_back({task->id(), task->url(), task->output_path(),
                           task->status(), task->downloaded_bytes(),
                           task->total_bytes(), task->speed(),
                           task->error_message(), task->get_priority()});
        }
        std::sort(out.begin(), out.end(),
                  [](const auto& a, const auto& b) { return a.id < b.id; });
        return out;
    }

private:
    std::filesystem::path path_;
};

} // namespace

FALCON_REGISTER_CHECKPOINT_CONFORMANCE(FileCheckpointConformanceTest,
                                       new FileCheckpointMedium())
