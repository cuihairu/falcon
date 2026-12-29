/**
 * @file provider_isolation.hpp
 * @brief PLUGCAT-009 out-of-process provider host framing and sandbox matrix
 *
 * Provides a supervised child-process IPC boundary for partially trusted
 * native providers: length-prefixed CRC-checked frames, host-enforced file
 * scope and network egress allowlists, bounded frames, timeout termination,
 * crash detection and bounded restart. OS-level sandbox support is declared
 * honestly: a platform is never labelled sandbox-supported unless an enforced
 * and verified OS sandbox exists for this build.
 */
#ifndef FALCON_PROVIDER_ISOLATION_HPP
#define FALCON_PROVIDER_ISOLATION_HPP

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace falcon {

enum class IsolationPlatform { Windows, Linux, MacOS, Unknown };
enum class SandboxSupport { Unsupported, Verified };

struct SandboxCapability {
    IsolationPlatform platform = IsolationPlatform::Unknown;
    SandboxSupport support = SandboxSupport::Unsupported;
    bool out_of_process = false;
    bool file_scope_enforced = false;
    bool network_egress_enforced = false;
    bool timeout_enforced = false;
    bool crash_restart = false;
    bool resource_limits = false;
    std::string unsupported_reason;
};

struct ProviderIpcPolicy {
    std::uint16_t protocol_version = 1u;
    std::vector<std::string> allowed_file_roots;
    std::vector<std::string> allowed_network_hosts;
    std::uint32_t max_frame_bytes = 65536u;
    std::uint32_t timeout_ms = 1000u;
    std::uint32_t max_restarts = 2u;
    std::uint32_t max_in_flight = 1u;
};

struct ProviderIpcResult {
    bool ok = false;
    std::string reason_code;
    std::uint8_t response_kind = 0u;
    std::string payload;
    std::uint32_t restart_count = 0u;
    bool sandbox_verified = false;
};

enum : std::uint8_t {
    kIpcPing = 1u,
    kIpcPong = 2u,
    kIpcOpenFile = 3u,
    kIpcFileData = 4u,
    kIpcHttpGet = 5u,
    kIpcHttpData = 6u,
    kIpcError = 7u,
    kIpcCrash = 8u,
    kIpcSleep = 9u,
    kIpcShutdown = 10u,
};

SandboxCapability current_platform_capability();
std::vector<SandboxCapability> sandbox_matrix();
bool is_sandbox_supported(IsolationPlatform platform);

bool path_in_allowlist(const std::string& path,
                       const std::vector<std::string>& roots);
bool host_in_allowlist(const std::string& host_or_url,
                       const std::vector<std::string>& hosts);
std::uint32_t ipc_crc32(const char* data, std::size_t size);
std::string encode_ipc_frame(std::uint16_t version, std::uint8_t kind,
                             std::uint32_t sequence, const std::string& payload);
bool decode_ipc_frame(const std::string& bytes, std::uint16_t& version,
                      std::uint8_t& kind, std::uint32_t& sequence,
                      std::string& payload);

class ProviderIpcHost {
public:
    explicit ProviderIpcHost(ProviderIpcPolicy policy);
    ~ProviderIpcHost();
    ProviderIpcHost(const ProviderIpcHost&) = delete;
    ProviderIpcHost& operator=(const ProviderIpcHost&) = delete;

    bool start(const std::string& executable,
               const std::vector<std::string>& args,
               std::string& error);
    ProviderIpcResult request(std::uint8_t kind, const std::string& payload);
    void stop();

    std::uint32_t restart_count() const noexcept;
    std::uint32_t crash_count() const noexcept;
    std::uint32_t timeout_count() const noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

/** Reference provider child loop used by independent consumer verification. */
int run_provider_ipc_child(int argc, char** argv);

} // namespace falcon

#endif // FALCON_PROVIDER_ISOLATION_HPP
