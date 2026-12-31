/**
 * @file provider_isolation.cpp
 * @brief PLUGCAT-009 out-of-process provider host implementation
 */
#include <falcon/provider_isolation.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <thread>

#if defined(_WIN32)
#  include <windows.h>
#else
#  include <cerrno>
#  include <csignal>
#  include <fcntl.h>
#  include <signal.h>
#  include <sys/types.h>
#  include <sys/wait.h>
#  include <unistd.h>
#endif

namespace falcon {
namespace {

constexpr std::size_t kHeaderSize = 20u;
constexpr char kMagic0 = 'F';
constexpr char kMagic1 = 'P';
constexpr char kMagic2 = 'I';
constexpr char kMagic3 = '1';

void put_le16(char* dst, std::uint16_t v) {
    dst[0] = static_cast<char>(v & 0xffu);
    dst[1] = static_cast<char>((v >> 8) & 0xffu);
}
void put_le32(char* dst, std::uint32_t v) {
    dst[0] = static_cast<char>(v & 0xffu);
    dst[1] = static_cast<char>((v >> 8) & 0xffu);
    dst[2] = static_cast<char>((v >> 16) & 0xffu);
    dst[3] = static_cast<char>((v >> 24) & 0xffu);
}
std::uint16_t get_le16(const char* src) {
    return static_cast<std::uint16_t>(
        (static_cast<unsigned char>(src[0])) |
        (static_cast<unsigned char>(src[1]) << 8));
}
std::uint32_t get_le32(const char* src) {
    return static_cast<std::uint32_t>(static_cast<unsigned char>(src[0])) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(src[1])) << 8) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(src[2])) << 16) |
           (static_cast<std::uint32_t>(static_cast<unsigned char>(src[3])) << 24);
}

std::string normalize_fs_path(std::string value) {
    for (char& ch : value) {
        if (ch == '\\') ch = '/';
    }
    while (value.size() > 1u && value.back() == '/') value.pop_back();
    return value;
}

std::string lowercase_ascii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

std::string extract_host(const std::string& host_or_url) {
    std::string value = host_or_url;
    const std::size_t scheme = value.find("://");
    if (scheme != std::string::npos) value = value.substr(scheme + 3u);
    const std::size_t slash = value.find_first_of("/?#");
    if (slash != std::string::npos) value = value.substr(0, slash);
    const std::size_t at = value.rfind('@');
    if (at != std::string::npos) value = value.substr(at + 1u);
    const std::size_t colon = value.find(':');
    if (colon != std::string::npos) value = value.substr(0, colon);
    return lowercase_ascii(value);
}

SandboxCapability make_capability(IsolationPlatform platform,
                                  const char* reason) {
    SandboxCapability cap;
    cap.platform = platform;
    cap.support = SandboxSupport::Unsupported;
    cap.out_of_process = true;
    cap.file_scope_enforced = true;
    cap.network_egress_enforced = true;
    cap.timeout_enforced = true;
    cap.crash_restart = true;
    cap.resource_limits = true;
    cap.unsupported_reason = reason;
    return cap;
}

struct IpcFrame {
    std::uint8_t kind = 0u;
    std::uint32_t sequence = 0u;
    std::string payload;
    std::string error;
};

// Portable binary read/write over a pipe handle or file descriptor.
#if defined(_WIN32)
using NativeHandle = HANDLE;
NativeHandle invalid_fd() { return INVALID_HANDLE_VALUE; }

bool native_read(NativeHandle h, char* buf, std::size_t max_bytes,
                 std::size_t& out_bytes) {
    DWORD n = 0;
    if (!ReadFile(h, buf, static_cast<DWORD>(max_bytes), &n, nullptr)) return false;
    out_bytes = static_cast<std::size_t>(n);
    return true;
}
bool native_write(NativeHandle h, const char* buf, std::size_t bytes) {
    DWORD written = 0;
    while (written < bytes) {
        DWORD n = 0;
        if (!WriteFile(h, buf + written,
                       static_cast<DWORD>(bytes - written), &n, nullptr)) {
            return false;
        }
        if (n == 0) return false;
        written += n;
    }
    return true;
}
void native_close(NativeHandle& h) {
    if (h != INVALID_HANDLE_VALUE && h != nullptr) {
        CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
}
std::string quoted_arg(const std::string& arg) {
    std::string out = "\"";
    for (char ch : arg) {
        if (ch == '"') out += "\\\"";
        else out += ch;
    }
    out += '"';
    return out;
}
#else
using NativeHandle = int;
NativeHandle invalid_fd() { return -1; }

bool native_read(NativeHandle h, char* buf, std::size_t max_bytes,
                 std::size_t& out_bytes) {
    const ssize_t n = ::read(h, buf, max_bytes);
    if (n < 0 && errno == EINTR) return true; // retry by caller loop
    if (n <= 0) return false;
    out_bytes = static_cast<std::size_t>(n);
    return true;
}
// POSIX terminates the process with SIGPIPE when writing to a pipe whose
// reader has exited; ignore it so native_write can report EPIPE and the host
// can handle a crashed provider instead of dying with a signal.
void ignore_sigpipe_once() {
    static std::once_flag once;
    std::call_once(once, [] {
        struct sigaction action {};
        action.sa_handler = SIG_IGN;
        sigemptyset(&action.sa_mask);
        action.sa_flags = 0;
        ::sigaction(SIGPIPE, &action, nullptr);
    });
}

bool native_write(NativeHandle h, const char* buf, std::size_t bytes) {
    ignore_sigpipe_once();
    std::size_t written = 0;
    while (written < bytes) {
        const ssize_t n = ::write(h, buf + written, bytes - written);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        written += static_cast<std::size_t>(n);
    }
    return true;
}
void native_close(NativeHandle& h) {
    if (h >= 0) {
        ::close(h);
        h = -1;
    }
}
#endif

bool read_some(NativeHandle h, char* buf, std::size_t max_bytes,
               std::size_t& out_bytes) {
    out_bytes = 0;
#if defined(_WIN32)
    return native_read(h, buf, max_bytes, out_bytes);
#else
    for (int attempt = 0; attempt < 8; ++attempt) {
        const ssize_t n = ::read(h, buf, max_bytes);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return false;
        out_bytes = static_cast<std::size_t>(n);
        return true;
    }
    return false;
#endif
}

} // namespace

std::uint32_t ipc_crc32(const char* data, std::size_t size) {
    std::uint32_t crc = 0xffffffffu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= static_cast<unsigned char>(data[i]);
        for (int bit = 0; bit < 8; ++bit) {
            crc = (crc >> 1) ^ ((crc & 1u) ? 0xedb88320u : 0u);
        }
    }
    return crc ^ 0xffffffffu;
}

std::string encode_ipc_frame(std::uint16_t version, std::uint8_t kind,
                             std::uint32_t sequence, const std::string& payload) {
    std::string out(kHeaderSize, '\0');
    char* head = &out[0];
    head[0] = kMagic0;
    head[1] = kMagic1;
    head[2] = kMagic2;
    head[3] = kMagic3;
    put_le16(head + 4, version);
    head[6] = static_cast<char>(kind);
    head[7] = 0;
    put_le32(head + 8, sequence);
    put_le32(head + 12, static_cast<std::uint32_t>(payload.size()));
    std::string crc_input(head + 4, 12u);
    crc_input.append(payload);
    put_le32(head + 16, ipc_crc32(crc_input.data(), crc_input.size()));
    out.append(payload);
    return out;
}

bool decode_ipc_frame(const std::string& bytes, std::uint16_t& version,
                      std::uint8_t& kind, std::uint32_t& sequence,
                      std::string& payload) {
    if (bytes.size() < kHeaderSize) return false;
    const char* head = bytes.data();
    if (head[0] != kMagic0 || head[1] != kMagic1 ||
        head[2] != kMagic2 || head[3] != kMagic3 || head[7] != 0) {
        return false;
    }
    const std::uint32_t length = get_le32(head + 12);
    if (length > 64u * 1024u * 1024u ||
        bytes.size() != kHeaderSize + static_cast<std::size_t>(length)) {
        return false;
    }
    std::string crc_input(head + 4, 12u);
    crc_input.append(head + kHeaderSize, length);
    if (get_le32(head + 16) != ipc_crc32(crc_input.data(), crc_input.size())) {
        return false;
    }
    version = get_le16(head + 4);
    kind = static_cast<std::uint8_t>(head[6]);
    sequence = get_le32(head + 8);
    payload.assign(head + kHeaderSize, length);
    return true;
}

bool path_in_allowlist(const std::string& path,
                       const std::vector<std::string>& roots) {
    if (roots.empty()) return false;
    const std::string normalized = normalize_fs_path(path);
    if (normalized.empty() || normalized == "/") return false;
    // Reject traversal segments before prefix matching to prevent escape.
    const std::string marker = "/../";
    if (normalized.find("..") != std::string::npos &&
        (normalized.compare(0, 3, "../") == 0 ||
         normalized.find(marker) != std::string::npos ||
         normalized.size() >= 2 &&
             normalized.compare(normalized.size() - 3, 3, "/..") == 0)) {
        return false;
    }
    for (const auto& raw : roots) {
        const std::string root = normalize_fs_path(raw);
        if (root.empty()) continue;
        if (normalized == root) return true;
        if (normalized.size() > root.size() &&
            normalized.compare(0, root.size(), root) == 0 &&
            normalized[root.size()] == '/') {
            return true;
        }
    }
    return false;
}

bool host_in_allowlist(const std::string& host_or_url,
                       const std::vector<std::string>& hosts) {
    const std::string host = extract_host(host_or_url);
    if (host.empty() || hosts.empty()) return false;
    for (const auto& allowed : hosts) {
        const std::string candidate = extract_host(allowed);
        if (!candidate.empty() && candidate == host) return true;
    }
    return false;
}

SandboxCapability current_platform_capability() {
#if defined(_WIN32)
    return make_capability(
        IsolationPlatform::Windows,
        "out-of-process IPC and host policy enforced; AppContainer/Job Object "
        "OS sandbox not enabled or verified in this build");
#elif defined(__APPLE__)
    return make_capability(
        IsolationPlatform::MacOS,
        "out-of-process IPC and host policy enforced; macOS Seatbelt sandbox "
        "not enabled or verified in this build");
#elif defined(__linux__)
    return make_capability(
        IsolationPlatform::Linux,
        "out-of-process IPC and host policy enforced; seccomp/namespace sandbox "
        "not enabled or verified in this build");
#else
    return make_capability(
        IsolationPlatform::Unknown,
        "out-of-process IPC and host policy enforced; no verified OS sandbox");
#endif
}

std::vector<SandboxCapability> sandbox_matrix() {
    return {
        make_capability(IsolationPlatform::Windows,
                        "AppContainer/Job Object sandbox not verified"),
        make_capability(IsolationPlatform::Linux,
                        "seccomp/namespace sandbox not verified"),
        make_capability(IsolationPlatform::MacOS,
                        "macOS Seatbelt sandbox not verified"),
    };
}

bool is_sandbox_supported(IsolationPlatform platform) {
    for (const auto& cap : sandbox_matrix()) {
        if (cap.platform == platform) return cap.support == SandboxSupport::Verified;
    }
    return false;
}

struct ProviderIpcHost::Impl {
    explicit Impl(ProviderIpcPolicy p) : policy(std::move(p)) {}

    ProviderIpcPolicy policy;
    std::string executable;
    std::vector<std::string> args;
    bool running = false;
    std::uint32_t sequence = 0u;
    std::uint32_t restarts = 0u;
    std::uint32_t crashes = 0u;
    std::uint32_t timeouts = 0u;
    std::uint32_t in_flight = 0u;
    bool reader_eof = false;
    std::string read_buffer;
    std::deque<IpcFrame> frames;
    std::mutex mutex;
    std::condition_variable cv;
    std::thread reader;

#if defined(_WIN32)
    HANDLE child_process = nullptr;
    HANDLE child_thread = nullptr;
    HANDLE pipe_to_child = INVALID_HANDLE_VALUE;
    HANDLE pipe_from_child = INVALID_HANDLE_VALUE;
#else
    pid_t child_pid = -1;
    int pipe_to_child = -1;
    int pipe_from_child = -1;
#endif

    static void reader_loop(Impl* self) {
        char buf[4096];
        for (;;) {
            std::size_t got = 0;
            if (!read_some(self->pipe_from_child, buf, sizeof(buf), got)) break;
            {
                std::lock_guard<std::mutex> lock(self->mutex);
                self->read_buffer.append(buf, got);
                while (self->read_buffer.size() >= kHeaderSize) {
                    const std::uint32_t length =
                        get_le32(self->read_buffer.data() + 12);
                    if (length > 64u * 1024u * 1024u ||
                        length > self->policy.max_frame_bytes) {
                        IpcFrame bad;
                        bad.error = "invalid_frame_size";
                        self->frames.push_back(std::move(bad));
                        self->reader_eof = true;
                        self->cv.notify_all();
                        return;
                    }
                    const std::size_t total = kHeaderSize + static_cast<std::size_t>(length);
                    if (self->read_buffer.size() < total) break;
                    const std::string raw = self->read_buffer.substr(0, total);
                    self->read_buffer.erase(0, total);
                    std::uint16_t version = 0;
                    std::uint8_t kind = 0;
                    std::uint32_t sequence = 0;
                    std::string payload;
                    IpcFrame frame;
                    if (!decode_ipc_frame(raw, version, kind, sequence, payload)) {
                        frame.error = "invalid_frame_crc_or_magic";
                    } else if (version != self->policy.protocol_version ||
                               version != 1u) {
                        frame.error = "incompatible_ipc_version";
                    } else {
                        frame.kind = kind;
                        frame.sequence = sequence;
                        frame.payload = std::move(payload);
                    }
                    self->frames.push_back(std::move(frame));
                }
                self->cv.notify_all();
            }
        }
        {
            std::lock_guard<std::mutex> lock(self->mutex);
            self->reader_eof = true;
            self->cv.notify_all();
        }
    }

    bool spawn(std::string& error);
    void kill_and_cleanup();
};

bool ProviderIpcHost::Impl::spawn(std::string& error) {
    if (executable.empty()) {
        error = "missing_child_executable";
        return false;
    }
#if defined(_WIN32)
    SECURITY_ATTRIBUTES sa;
    ZeroMemory(&sa, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE to_child_read = INVALID_HANDLE_VALUE;
    HANDLE from_child_write = INVALID_HANDLE_VALUE;
    if (!CreatePipe(&to_child_read, &pipe_to_child, &sa, 0) ||
        !CreatePipe(&pipe_from_child, &from_child_write, &sa, 0)) {
        error = "pipe_creation_failed";
        native_close(to_child_read);
        native_close(from_child_write);
        return false;
    }
    SetHandleInformation(pipe_to_child, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(pipe_from_child, HANDLE_FLAG_INHERIT, 0);
    std::string cmdline = quoted_arg(executable);
    for (const auto& arg : args) cmdline += " " + quoted_arg(arg);
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = to_child_read;
    si.hStdOutput = from_child_write;
    si.hStdError = from_child_write;
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const BOOL ok = CreateProcessA(
        nullptr, const_cast<char*>(cmdline.c_str()), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    native_close(to_child_read);
    native_close(from_child_write);
    if (!ok) {
        error = "create_process_failed";
        native_close(pipe_to_child);
        native_close(pipe_from_child);
        return false;
    }
    child_process = pi.hProcess;
    child_thread = pi.hThread;
#else
    int to_child[2] = {-1, -1};
    int from_child[2] = {-1, -1};
    if (::pipe(to_child) != 0 || ::pipe(from_child) != 0) {
        error = "pipe_creation_failed";
        if (to_child[0] >= 0) ::close(to_child[0]);
        if (to_child[1] >= 0) ::close(to_child[1]);
        if (from_child[0] >= 0) ::close(from_child[0]);
        if (from_child[1] >= 0) ::close(from_child[1]);
        return false;
    }
    std::vector<char*> argv;
    argv.push_back(const_cast<char*>(executable.c_str()));
    for (const auto& arg : args) argv.push_back(const_cast<char*>(arg.c_str()));
    argv.push_back(nullptr);
    // A close-on-exec status pipe lets the parent distinguish a successful
    // exec (EOF) from a failed one (errno written by the child).
    int exec_status[2] = {-1, -1};
    if (::pipe(exec_status) != 0) {
        error = "pipe_creation_failed";
        ::close(to_child[0]); ::close(to_child[1]);
        ::close(from_child[0]); ::close(from_child[1]);
        return false;
    }
    if (::fcntl(exec_status[1], F_SETFD, FD_CLOEXEC) != 0) {
        error = "pipe_creation_failed";
        ::close(exec_status[0]); ::close(exec_status[1]);
        ::close(to_child[0]); ::close(to_child[1]);
        ::close(from_child[0]); ::close(from_child[1]);
        return false;
    }
    const pid_t pid = ::fork();
    if (pid < 0) {
        error = "fork_failed";
        ::close(exec_status[0]); ::close(exec_status[1]);
        ::close(to_child[0]); ::close(to_child[1]);
        ::close(from_child[0]); ::close(from_child[1]);
        return false;
    }
    if (pid == 0) {
        ::close(exec_status[0]);
        ::dup2(to_child[0], STDIN_FILENO);
        ::dup2(from_child[1], STDOUT_FILENO);
        ::close(to_child[0]); ::close(to_child[1]);
        ::close(from_child[0]); ::close(from_child[1]);
        ::execv(executable.c_str(), argv.data());
        const int exec_errno = errno;
        ssize_t ignored = ::write(exec_status[1], &exec_errno, sizeof(exec_errno));
        (void)ignored;
        ::_exit(127);
    }
    ::close(exec_status[1]);
    int exec_errno = 0;
    ssize_t got = -1;
    while (true) {
        got = ::read(exec_status[0], &exec_errno, sizeof(exec_errno));
        if (got >= 0 || errno != EINTR) break;
    }
    ::close(exec_status[0]);
    ::close(to_child[0]);
    ::close(from_child[1]);
    if (got > 0) {
        int status = 0;
        ::waitpid(pid, &status, 0);
        ::close(to_child[1]);
        ::close(from_child[0]);
        error = "create_process_failed";
        return false;
    }
    pipe_to_child = to_child[1];
    pipe_from_child = from_child[0];
    child_pid = pid;
#endif
    reader_eof = false;
    read_buffer.clear();
    frames.clear();
    reader = std::thread(&Impl::reader_loop, this);
    running = true;
    return true;
}

void ProviderIpcHost::Impl::kill_and_cleanup() {
    if (running) {
#if defined(_WIN32)
        if (child_process != nullptr) {
            // Request a graceful exit so the child can flush state before
            // falling back to forced termination.
            const std::string frame = encode_ipc_frame(1u, kIpcShutdown, 0u, "");
            DWORD written = 0;
            WriteFile(pipe_to_child, frame.data(),
                      static_cast<DWORD>(frame.size()), &written, nullptr);
            if (WaitForSingleObject(child_process, 500u) == WAIT_TIMEOUT) {
                TerminateProcess(child_process, 1u);
                WaitForSingleObject(child_process, 2000u);
            }
        }
#else
        if (child_pid > 0) {
            const std::string frame = encode_ipc_frame(1u, kIpcShutdown, 0u, "");
            ignore_sigpipe_once();
            (void)::write(pipe_to_child, frame.data(), frame.size());
            bool exited = false;
            for (int i = 0; i < 50; ++i) {
                int status = 0;
                if (::waitpid(child_pid, &status, WNOHANG) == child_pid) {
                    exited = true;
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(10));
            }
            if (!exited) {
                ::kill(child_pid, SIGKILL);
                int status = 0;
                ::waitpid(child_pid, &status, 0);
            }
            child_pid = -1;
        }
#endif
        native_close(pipe_to_child);
        native_close(pipe_from_child);
        if (reader.joinable()) reader.join();
#if defined(_WIN32)
        if (child_thread != nullptr) { CloseHandle(child_thread); child_thread = nullptr; }
        if (child_process != nullptr) { CloseHandle(child_process); child_process = nullptr; }
#endif
        running = false;
    }
    {
        std::lock_guard<std::mutex> lock(mutex);
        frames.clear();
        read_buffer.clear();
        reader_eof = true;
        in_flight = 0;
    }
}

ProviderIpcHost::ProviderIpcHost(ProviderIpcPolicy policy)
    : impl_(std::make_unique<Impl>(std::move(policy))) {}

ProviderIpcHost::~ProviderIpcHost() { stop(); }

bool ProviderIpcHost::start(const std::string& executable,
                            const std::vector<std::string>& args,
                            std::string& error) {
    stop();
    impl_->restarts = 0u;
    impl_->crashes = 0u;
    impl_->timeouts = 0u;
    impl_->sequence = 0u;
    impl_->executable = executable;
    impl_->args = args;
    return impl_->spawn(error);
}

ProviderIpcResult ProviderIpcHost::request(std::uint8_t kind,
                                           const std::string& payload) {
    ProviderIpcResult result;
    result.sandbox_verified = false;
    if (!impl_->running) {
        result.reason_code = "host_not_started";
        return result;
    }
    if (impl_->policy.protocol_version != 1u) {
        result.reason_code = "unsupported_ipc_version";
        return result;
    }
    if (payload.size() > impl_->policy.max_frame_bytes) {
        result.reason_code = "frame_too_large";
        return result;
    }
    if (kind == kIpcOpenFile &&
        !path_in_allowlist(payload, impl_->policy.allowed_file_roots)) {
        result.reason_code = "file_scope_denied";
        return result;
    }
    if (kind == kIpcHttpGet &&
        !host_in_allowlist(payload, impl_->policy.allowed_network_hosts)) {
        result.reason_code = "network_egress_denied";
        return result;
    }
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        if (impl_->in_flight >= impl_->policy.max_in_flight) {
            result.reason_code = "too_many_in_flight";
            return result;
        }
        impl_->in_flight++;
    }

    std::uint32_t sequence = 0u;
    {
        std::lock_guard<std::mutex> lock(impl_->mutex);
        sequence = ++impl_->sequence;
    }
    const std::string frame = encode_ipc_frame(
        static_cast<std::uint16_t>(impl_->policy.protocol_version),
        kind, sequence, payload);
    if (!native_write(impl_->pipe_to_child, frame.data(), frame.size())) {
        result.reason_code = "provider_crashed";
        impl_->kill_and_cleanup();
        impl_->crashes++;
        if (impl_->restarts < impl_->policy.max_restarts) {
            std::string err;
            if (impl_->spawn(err)) {
                impl_->restarts++;
                result.reason_code = "provider_crashed_restarted";
            } else {
                result.reason_code = "provider_restart_failed";
            }
        } else {
            result.reason_code = "provider_unavailable";
        }
        result.restart_count = impl_->restarts;
        return result;
    }

    enum class WaitOutcome { Response, Eof, Timeout };
    WaitOutcome outcome = WaitOutcome::Timeout;
    IpcFrame response;
    {
        std::unique_lock<std::mutex> lock(impl_->mutex);
        const bool ready = impl_->cv.wait_for(
            lock, std::chrono::milliseconds(impl_->policy.timeout_ms),
            [&] { return !impl_->frames.empty() || impl_->reader_eof; });
        if (!ready) {
            outcome = WaitOutcome::Timeout;
        } else if (!impl_->frames.empty()) {
            response = std::move(impl_->frames.front());
            impl_->frames.pop_front();
            outcome = WaitOutcome::Response;
        } else {
            outcome = WaitOutcome::Eof;
        }
        impl_->in_flight = 0u;
    }

    if (outcome != WaitOutcome::Response || !response.error.empty()) {
        const bool timed_out = (outcome == WaitOutcome::Timeout);
        const char* code = timed_out ? "provider_timeout"
                                     : "provider_crashed";
        impl_->kill_and_cleanup();
        if (timed_out) impl_->timeouts++;
        else impl_->crashes++;
        if (impl_->restarts < impl_->policy.max_restarts) {
            std::string err;
            if (impl_->spawn(err)) {
                impl_->restarts++;
                result.reason_code = std::string(code) + "_restarted";
            } else {
                result.reason_code = "provider_restart_failed";
            }
        } else {
            result.reason_code = "provider_unavailable";
        }
        result.restart_count = impl_->restarts;
        return result;
    }
    if (response.sequence != sequence) {
        result.reason_code = "ipc_sequence_mismatch";
        return result;
    }
    if (response.kind == kIpcError) {
        result.ok = false;
        result.reason_code = response.payload.empty() ? "provider_error"
                                                      : response.payload;
        return result;
    }
    result.ok = true;
    result.reason_code = "ok";
    result.response_kind = response.kind;
    result.payload = std::move(response.payload);
    result.restart_count = impl_->restarts;
    return result;
}

void ProviderIpcHost::stop() { impl_->kill_and_cleanup(); }
std::uint32_t ProviderIpcHost::restart_count() const noexcept { return impl_->restarts; }
std::uint32_t ProviderIpcHost::crash_count() const noexcept { return impl_->crashes; }
std::uint32_t ProviderIpcHost::timeout_count() const noexcept { return impl_->timeouts; }

int run_provider_ipc_child(int argc, char** argv) {
    const std::string allowed_root = argc > 1 ? normalize_fs_path(argv[1]) : "";
#if defined(_WIN32)
    NativeHandle in = GetStdHandle(STD_INPUT_HANDLE);
    NativeHandle out = GetStdHandle(STD_OUTPUT_HANDLE);
#else
    NativeHandle in = STDIN_FILENO;
    NativeHandle out = STDOUT_FILENO;
#endif
    std::string buffer;
    char buf[4096];
    for (;;) {
        std::size_t got = 0;
        if (!read_some(in, buf, sizeof(buf), got)) break;
        buffer.append(buf, got);
        while (buffer.size() >= kHeaderSize) {
            const std::uint32_t length = get_le32(buffer.data() + 12);
            if (length > 64u * 1024u * 1024u) return 2;
            const std::size_t total = kHeaderSize + static_cast<std::size_t>(length);
            if (buffer.size() < total) break;
            const std::string raw = buffer.substr(0, total);
            buffer.erase(0, total);
            std::uint16_t version = 0;
            std::uint8_t kind = 0;
            std::uint32_t request_sequence = 0;
            std::string payload;
            if (!decode_ipc_frame(raw, version, kind, request_sequence, payload) ||
                version != 1u) {
                return 3;
            }
            std::uint8_t response_kind = kIpcError;
            std::string response_payload;
            switch (kind) {
                case kIpcPing:
                    response_kind = kIpcPong;
                    response_payload = "pong";
                    break;
                case kIpcOpenFile: {
                    std::vector<std::string> roots{allowed_root};
                    if (!path_in_allowlist(payload, roots)) {
                        response_payload = "child_file_denied";
                    } else {
                        std::ifstream file(payload, std::ios::binary);
                        if (!file) {
                            response_payload = "child_file_missing";
                        } else {
                            std::string content(4096u, '\0');
                            file.read(&content[0], 4096);
                            content.resize(static_cast<std::size_t>(file.gcount()));
                            response_kind = kIpcFileData;
                            response_payload = std::move(content);
                        }
                    }
                    break;
                }
                case kIpcHttpGet:
                    if (extract_host(payload) == "allowed.example") {
                        response_kind = kIpcHttpData;
                        response_payload = "200 ok";
                    } else {
                        response_payload = "child_network_denied";
                    }
                    break;
                case kIpcCrash:
                    std::_Exit(42);
                case kIpcSleep:
                    std::this_thread::sleep_for(std::chrono::seconds(5));
                    response_kind = kIpcPong;
                    response_payload = "late";
                    break;
                case kIpcShutdown:
                    return 0;
                default:
                    response_payload = "unknown_request_kind";
                    break;
            }
            const std::string out_frame = encode_ipc_frame(
                1u, response_kind, request_sequence, response_payload);
            if (!native_write(out, out_frame.data(), out_frame.size())) return 4;
        }
    }
    return 0;
}

} // namespace falcon
