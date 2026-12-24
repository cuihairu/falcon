#include <falcon/output_reservation.hpp>

#include <falcon/exceptions.hpp>

#include <filesystem>
#include <system_error>
#include <cstdint>
#include <cwctype>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace falcon {
namespace {

[[noreturn]] void throw_io(const std::string& message) {
    throw FileIOException(message);
}

void create_or_validate_temp_file(const std::filesystem::path& path) {
#ifdef _WIN32
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ, nullptr, CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
        return;
    }
    const DWORD error = GetLastError();
    if (error != ERROR_FILE_EXISTS && error != ERROR_ALREADY_EXISTS) {
        throw_io("Failed to create temporary output: " + path.string());
    }
    const DWORD attributes = GetFileAttributesW(path.c_str());
    if (attributes == INVALID_FILE_ATTRIBUTES ||
        (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 ||
        (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        throw_io("Temporary output is not a regular file: " + path.string());
    }
#else
    const int fd = ::open(path.c_str(), O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd >= 0) {
        ::close(fd);
        return;
    }
    if (errno != EEXIST) {
        throw_io("Failed to create temporary output: " + path.string());
    }
    struct stat info {};
    if (::lstat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) {
        throw_io("Temporary output is not a regular file: " + path.string());
    }
#endif
}

#ifdef _WIN32
std::wstring windows_mutex_name(const std::filesystem::path& absolute_path) {
    std::uint64_t first = UINT64_C(14695981039346656037);
    std::uint64_t second = UINT64_C(7809847782465536322);
    for (wchar_t ch : absolute_path.native()) {
        const auto value = static_cast<std::uint32_t>(std::towlower(ch));
        first = (first ^ value) * UINT64_C(1099511628211);
        second = (second ^ (value + UINT32_C(0x9e3779b9))) *
                 UINT64_C(14029467366897019727);
    }
    constexpr wchar_t digits[] = L"0123456789abcdef";
    std::wstring name = L"Local\\Falcon.Output.";
    for (const auto value : {first, second}) {
        for (int shift = 60; shift >= 0; shift -= 4) {
            name.push_back(digits[(value >> shift) & 0x0f]);
        }
    }
    return name;
}
#endif

}  // namespace

struct OutputReservation::Impl {
    std::string final_path;
    std::string temporary_path;
#ifdef _WIN32
    HANDLE lock = nullptr;
    bool owns_lock = false;
#else
    int lock = -1;
#endif

    ~Impl() {
#ifdef _WIN32
        if (lock != nullptr) {
            if (owns_lock) ReleaseSemaphore(lock, 1, nullptr);
            CloseHandle(lock);
        }
#else
        if (lock >= 0) {
            ::flock(lock, LOCK_UN);
            ::close(lock);
        }
#endif
    }
};

OutputReservation::OutputReservation(std::unique_ptr<Impl> impl)
    : impl_(std::move(impl)) {}

OutputReservation::~OutputReservation() = default;

std::shared_ptr<OutputReservation> OutputReservation::acquire(
    const std::string& final_path, bool allow_existing_final) {
    if (final_path.empty()) throw_io("Output path is empty");

    std::error_code ec;
    auto absolute = std::filesystem::absolute(final_path, ec);
    if (ec) throw_io("Failed to resolve output path: " + ec.message());
    absolute = absolute.lexically_normal();
    const auto parent = absolute.parent_path();
    if (!parent.empty() && !std::filesystem::is_directory(parent, ec)) {
        throw_io("Output directory does not exist: " + parent.string());
    }
    if (ec) throw_io("Failed to inspect output directory: " + ec.message());

    const auto status = std::filesystem::symlink_status(absolute, ec);
    if (!ec && status.type() != std::filesystem::file_type::not_found) {
        if (!std::filesystem::is_regular_file(status)) {
            throw_io("Output path is not a regular file: " + absolute.string());
        }
        if (!allow_existing_final) {
            throw_io("Output file already exists: " + absolute.string());
        }
    } else if (ec != std::errc::no_such_file_or_directory && ec) {
        throw_io("Failed to inspect output path: " + ec.message());
    }

    auto impl = std::make_unique<Impl>();
    impl->final_path = std::filesystem::path(final_path).lexically_normal().string();
    impl->temporary_path = impl->final_path + ".falcon.tmp";
#ifdef _WIN32
    const auto mutex_name = windows_mutex_name(absolute);
    impl->lock = CreateSemaphoreW(nullptr, 1, 1, mutex_name.c_str());
    if (impl->lock == nullptr) {
        throw_io("Failed to create output reservation semaphore: " + impl->final_path);
    }
    const DWORD wait = WaitForSingleObject(impl->lock, 0);
    if (wait != WAIT_OBJECT_0) {
        CloseHandle(impl->lock);
        impl->lock = nullptr;
        throw_io("Output path is already reserved: " + impl->final_path);
    }
    impl->owns_lock = true;
#else
    const auto lock_path = absolute.string() + ".falcon.lock";
    impl->lock = ::open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
    if (impl->lock < 0 || ::flock(impl->lock, LOCK_EX | LOCK_NB) != 0) {
        if (impl->lock >= 0) ::close(impl->lock);
        impl->lock = -1;
        throw_io("Output path is already reserved: " + impl->final_path);
    }
#endif

    // DLC-105d: with pending commit intent (.falcon.commit), source temp file may already have been renamed away;
    // pre-creating 0-byte temp file makes later recover misjudge source as replaced; skip precreate and let recover decide.
    std::error_code intent_ec;
    const bool has_commit_intent = std::filesystem::exists(
        impl->final_path + ".falcon.commit", intent_ec);
    if (!has_commit_intent) {
        create_or_validate_temp_file(impl->temporary_path);
    }
    return std::shared_ptr<OutputReservation>(
        new OutputReservation(std::move(impl)));
}

const std::string& OutputReservation::final_path() const noexcept {
    return impl_->final_path;
}

const std::string& OutputReservation::temporary_path() const noexcept {
    return impl_->temporary_path;
}

}  // namespace falcon
