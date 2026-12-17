#include <falcon/output_committer.hpp>
#include <falcon/detail/injection.hpp>

#include <filesystem>
#include <charconv>
#include <cstdint>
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

bool file_identity(const std::filesystem::path& path, std::uintmax_t& size,
                   std::int64_t& modified, std::error_code& ec)
{
    size = std::filesystem::file_size(path, ec);
    if (ec) return false;
    const auto stamp = std::filesystem::last_write_time(path, ec);
    if (ec) return false;
    modified = static_cast<std::int64_t>(stamp.time_since_epoch().count());
    return true;
}

bool flush_file(const std::filesystem::path& path, std::string* error)
{
    if (detail::inject_failure(detail::InjectPoint::OutputCommitFlush)) {
        if (error) *error = "Simulated disk-full durable flush failure";
        return false;
    }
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
    std::uintmax_t size = 0;
    std::int64_t modified = 0;
    std::error_code metadata_ec;
    if (!file_identity(source, size, modified, metadata_ec)) {
        if (error) *error = "Cannot read staged output identity: " + metadata_ec.message();
        return false;
    }
    std::uintmax_t old_size = 0;
    std::int64_t old_modified = 0;
    bool destination_existed = false;
    const auto destination_status = std::filesystem::symlink_status(final_path, metadata_ec);
    if (!metadata_ec && std::filesystem::exists(destination_status)) {
        if (!std::filesystem::is_regular_file(destination_status) ||
            !file_identity(final_path, old_size, old_modified, metadata_ec)) {
            if (error) *error = "Existing destination is not a regular file";
            return false;
        }
        destination_existed = true;
    } else if (metadata_ec && metadata_ec != std::errc::no_such_file_or_directory) {
        if (error) *error = "Cannot inspect existing destination: " + metadata_ec.message();
        return false;
    }
    const auto intent = intent_path(final_path);
    const auto staged = intent.string() + ".tmp";
    {
        std::ofstream out(staged, std::ios::binary | std::ios::trunc);
        if (!out) {
            if (error) *error = "Cannot create output commit intent";
            return false;
        }
        out << source.string() << '\n' << final_path.string() << '\n'
            << size << '\n' << modified << '\n'
            << (destination_existed ? 1 : 0) << '\n'
            << old_size << '\n' << old_modified << '\n';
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
    if (!recover(final_path, error, true)) return false;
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

bool OutputCommitter::complete(const std::string& final_path, std::string* error)
{
    const auto intent = intent_path(final_path);
    std::error_code ec;
    std::filesystem::remove(intent, ec);
    if (ec) {
        if (error) *error = "Cannot remove completed output commit intent: " + ec.message();
        return false;
    }
    return flush_directory(intent, error);
}

bool OutputCommitter::recover(const std::string& final_path, std::string* error,
                              bool keep_intent)
{
    const auto intent = intent_path(final_path);
    std::ifstream in(intent, std::ios::binary);
    if (!in) {
        if (error) *error = "No pending output commit intent";
        return false;
    }
    std::string source_text;
    std::string destination_text;
    std::string size_text;
    std::string modified_text;
    std::string existed_text;
    std::string old_size_text;
    std::string old_modified_text;
    std::string trailing;
    std::getline(in, source_text);
    std::getline(in, destination_text);
    std::getline(in, size_text);
    std::getline(in, modified_text);
    std::getline(in, existed_text);
    std::getline(in, old_size_text);
    std::getline(in, old_modified_text);
    const bool has_trailing = static_cast<bool>(std::getline(in, trailing));
    in.close();
    std::uintmax_t expected_size = 0;
    std::uintmax_t old_size = 0;
    std::int64_t expected_modified = 0;
    std::int64_t old_modified = 0;
    unsigned destination_existed = 0;
    const auto size_parse = std::from_chars(size_text.data(),
        size_text.data() + size_text.size(), expected_size);
    const auto modified_parse = std::from_chars(modified_text.data(),
        modified_text.data() + modified_text.size(), expected_modified);
    const auto existed_parse = std::from_chars(existed_text.data(),
        existed_text.data() + existed_text.size(), destination_existed);
    const auto old_size_parse = std::from_chars(old_size_text.data(),
        old_size_text.data() + old_size_text.size(), old_size);
    const auto old_modified_parse = std::from_chars(old_modified_text.data(),
        old_modified_text.data() + old_modified_text.size(), old_modified);
    if (has_trailing || source_text.empty() || destination_text != final_path ||
        size_parse.ec != std::errc{} || size_parse.ptr != size_text.data() + size_text.size() ||
        modified_parse.ec != std::errc{} ||
        modified_parse.ptr != modified_text.data() + modified_text.size() ||
        existed_parse.ec != std::errc{} ||
        existed_parse.ptr != existed_text.data() + existed_text.size() ||
        destination_existed > 1 || old_size_parse.ec != std::errc{} ||
        old_size_parse.ptr != old_size_text.data() + old_size_text.size() ||
        old_modified_parse.ec != std::errc{} ||
        old_modified_parse.ptr != old_modified_text.data() + old_modified_text.size()) {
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
        std::uintmax_t source_size = 0;
        std::int64_t source_modified = 0;
        if (!file_identity(source, source_size, source_modified, ec) ||
            source_size != expected_size || source_modified != expected_modified) {
            if (error) *error = "Pending output commit source changed after intent was written";
            return false;
        }
        const auto destination_status = std::filesystem::symlink_status(destination, ec);
        const bool destination_now_exists = !ec &&
            std::filesystem::exists(destination_status);
        if ((destination_existed == 0 && destination_now_exists) ||
            (destination_existed == 1 && (!destination_now_exists ||
             !std::filesystem::is_regular_file(destination_status)))) {
            if (error) *error = "Destination changed after output commit intent was written";
            return false;
        }
        if (destination_existed == 1) {
            std::uintmax_t current_size = 0;
            std::int64_t current_modified = 0;
            if (!file_identity(destination, current_size, current_modified, ec) ||
                current_size != old_size || current_modified != old_modified) {
                if (error) *error = "Destination changed after output commit intent was written";
                return false;
            }
        }
        if (!flush_file(source, error) || !publish(source, destination, error) ||
            !flush_directory(destination, error)) return false;
    } else {
        if (!std::filesystem::is_regular_file(destination, ec) || ec) {
            if (error) *error = "Pending output commit source and destination are both unavailable";
            return false;
        }
        std::uintmax_t destination_size = 0;
        std::int64_t destination_modified = 0;
        if (!file_identity(destination, destination_size, destination_modified, ec) ||
            destination_size != expected_size || destination_modified != expected_modified) {
            if (error) *error = "Destination does not match the pending output commit";
            return false;
        }
    }
    if (keep_intent) return true;
    std::filesystem::remove(intent, ec);
    if (ec) {
        if (error) *error = "Output published but commit intent cleanup failed: " + ec.message();
        return false;
    }
    if (!flush_directory(intent, error)) return false;
    return true;
}

} // namespace falcon
