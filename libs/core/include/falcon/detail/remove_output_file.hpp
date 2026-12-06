#pragma once

#include <filesystem>
#include <string>

namespace falcon::detail {

// Missing output is already removed. Reject directories and special files.
inline std::string remove_output_file(const std::filesystem::path& path)
{
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (status.type() == std::filesystem::file_type::not_found) {
        return {};
    }
    if (error) {
        return error.message();
    }
    if (!std::filesystem::is_regular_file(status)) {
        return "Output path is not a regular file";
    }
    std::filesystem::remove(path, error);
    return error ? error.message() : std::string{};
}

} // namespace falcon::detail
