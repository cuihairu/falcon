// Falcon local crash handler: writes a minidump for a crashed Falcon process.
// It is launched by falcon::install_crash_reporter and never loads the download
// engine, Qt, or account stack.

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#endif

namespace {

void usage() {
    std::fprintf(stderr,
                 "Usage: falcon-crash-handler --pid <pid> --output <file> "
                 "[--process <name>]\n");
}

}  // namespace

int main(int argc, char** argv) {
    std::string pid_text;
    std::string output;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--pid" && i + 1 < argc) pid_text = argv[++i];
        else if (arg == "--output" && i + 1 < argc) output = argv[++i];
        else if (arg == "--process" && i + 1 < argc) ++i;
        else if (arg == "--help" || arg == "-h") { usage(); return 0; }
    }
    if (pid_text.empty() || output.empty()) {
        usage();
        return 2;
    }

#ifdef _WIN32
    const DWORD pid = static_cast<DWORD>(std::stoul(pid_text));
    HANDLE process = ::OpenProcess(
        PROCESS_QUERY_INFORMATION | PROCESS_VM_READ | PROCESS_DUP_HANDLE,
        FALSE, pid);
    if (!process) {
        std::fprintf(stderr, "Falcon crash handler: OpenProcess(%lu) failed\n", pid);
        return 3;
    }

    std::filesystem::path path(output);
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    HANDLE file = ::CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "Falcon crash handler: cannot create %s\n", output.c_str());
        ::CloseHandle(process);
        return 4;
    }

    MINIDUMP_EXCEPTION_INFORMATION info{};
    info.ThreadId = ::GetCurrentThreadId();
    info.ExceptionPointers = nullptr;
    info.ClientPointers = FALSE;
    const BOOL ok = ::MiniDumpWriteDump(process, pid, file, MiniDumpNormal,
                                        &info, nullptr, nullptr);
    ::CloseHandle(file);
    ::CloseHandle(process);
    if (!ok) {
        std::fprintf(stderr, "Falcon crash handler: MiniDumpWriteDump failed\n");
        return 5;
    }
    return 0;
#else
    (void)pid_text;
    std::fprintf(stderr, "Falcon crash handler: unsupported platform\n");
    return 1;
#endif
}
