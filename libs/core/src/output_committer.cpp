#include <falcon/output_committer.hpp>

#include <filesystem>
#include <fstream>
#include <system_error>

#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <unistd.h>
#endif

namespace falcon {
namespace {

std::filesystem::path intent_path(const std::filesystem::path& final_path)
{
    return final_path.string() + ".falcon.commit";
}

bool flush_file(const std::filesystem::path& path, std::string* error)
{
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                              nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL,
                              nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        if (error) *error = "Cannot open commit intent for durable flush";
        return false;
    }
    const bool ok = FlushFileBuffers(file) != 0;
    CloseHandle(file);
    if (!ok && error) *error = "Cannot durably flush commit intent";
    return ok;
#else
    const int fd = ::open(path.c_str(), O_RDONLY);
    if (fd < 0) {
        if (error) *error = "Cannot open commit intent for durable flush";
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    if (!ok && error) *error = "Cannot durably flush commit intent";
    return ok;
#endif
}

bool flush_directory(const std::filesystem::path& path, std::string* error)
{
#ifdef _WIN32
    (void)path;
    (void)error;
    // MoveFileExW with MOVEFILE_WRITE_THROUGH supplies the Windows directory
    // metadata durability boundary for these renames.
    return true;
#else
    const auto parent = path.parent_path().empty()
        ? std::filesystem::path(".") : path.parent_path();
    const int fd = ::open(parent.c_str(), O_RDONLY | O_DIRECTORY);
    if (fd < 0) {
        if (error) *error = "Cannot open output directory for durable flush";
        return false;
    }
    const bool ok = ::fsync(fd) == 0;
    ::close(fd);
    if (!ok && error) *error = "Cannot durably flush output directory";
    return ok;
#endif
}

bool publish(const std::filesystem::path& source,
             const std::filesystem::path& destination,
             std::string* error)
{
#ifdef _WIN32
    if (MoveFileExW(source.c_str(), destination.c_str(),
                    MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        return true;
    }
    if (error) *error = "Atomic output rename failed (Windows error " +
                        std::to_string(GetLastError()) + ")";
    return false;
#else
    std::error_code ec;
    std::filesystem::rename(source, destination, ec);
    if (!ec) return true;
    if (error) *error = "Atomic output rename failed: " + ec.message();
    return false;
#endif
}

bool write_intent(const std::filesystem::path& source,
                  const std::filesystem::path& final_path,
                  std::string* error)
{
    const auto intent = intent_path(final_path);
    const auto staged = intent.string() + ".tmp";
    {
        std::ofstream out(staged, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "Cannot create output commit intent";
            return false;
        }
        out << source.string() << '\n' << final_path.string() << '\n';
        out.flush();
        if (!out) {
            if (error) *error = "Cannot write output commit intent";
            return false;
        }
    }
    if (!flush_file(staged, error) || !publish(staged, intent, error)) return false;
    return flush_directory(intent, error);
}

} // namespace

bool OutputCommitter::commit(const std::string& source_path,
                             const std::string& final_path,
                             std::string* error)
{
    if (source_path.empty() || final_path.empty()) {
        if (error) *error = "Output commit paths must not be empty";
        return false;
    }
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(source_path, ec);
    if (ec || !std::filesystem::is_regular_file(status)) {
        if (error) *error = "Output commit source is missing or not a regular file";
        return false;
    }
    const std::filesystem::path original(source_path);
    const std::filesystem::path destination(final_path);
    const bool same_directory = original.parent_path() == destination.parent_path();
    std::filesystem::path publish_source = original;
    if (!same_directory) {
        publish_source = destination.string() + ".falcon.copy.tmp";
        if (!std::filesystem::copy_file(original, publish_source,
                                        std::filesystem::copy_options::overwrite_existing,
                                        ec) || ec) {
            std::error_code cleanup_ec;
            std::filesystem::remove(publish_source, cleanup_ec);
            if (error) *error = "Cannot stage output on destination volume: " + ec.message();
            return false;
        }
    }
    if (!flush_file(publish_source, error)) return false;
    if (!write_intent(publish_source, destination, error)) return false;
    if (!recover(final_path, error)) return false;
    if (!same_directory) {
        std::filesystem::remove(original, ec);
        if (ec) {
            if (error) *error = "Output published but source cleanup failed: " + ec.message();
            return false;
        }
        if (!flush_directory(original, error)) return false;
    }
    return true;
}

bool OutputCommitter::recover(const std::string& final_path, std::string* error)
{
    const auto intent = intent_path(final_path);
    std::ifstream in(intent, std::ios::binary);
    if (!in) {
        if (error) *error = "No pending output commit intent";
        return false;
    }
    std::string source_text;
    std::string destination_text;
    std::string trailing;
    std::getline(in, source_text);
    std::getline(in, destination_text);
    const bool has_trailing = static_cast<bool>(std::getline(in, trailing));
    in.close();
    if (has_trailing || source_text.empty() || destination_text != final_path) {
        if (error) *error = "Invalid output commit intent";
        return false;
    }
    const std::filesystem::path source(source_text);
    const std::filesystem::path destination(destination_text);
    std::error_code ec;
    if (std::filesystem::exists(source, ec)) {
        const auto source_status = std::filesystem::symlink_status(source, ec);
        if (ec || !std::filesystem::is_regular_file(source_status)) {
            if (error) *error = "Pending output commit source is not a regular file";
            return false;
        }
        if (!flush_file(source, error) || !publish(source, destination, error) ||
            !flush_directory(destination, error)) return false;
    } else if (!std::filesystem::is_regular_file(destination, ec) || ec) {
        if (error) *error = "Pending output commit source and destination are both unavailable";
        return false;
    }
    std::filesystem::remove(intent, ec);
    if (ec) {
        if (error) *error = "Output published but commit intent cleanup failed: " + ec.message();
        return false;
    }
    if (!flush_directory(intent, error)) return false;
    return true;
}

} // namespace falcon
