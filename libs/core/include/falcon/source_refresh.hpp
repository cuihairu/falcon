#pragma once

#include <falcon/download_options.hpp>
#include <falcon/types.hpp>

#include <string>

namespace falcon {

// No status contains a URL, response header or credential.
enum class RefreshStatus {
    Queued,
    Validated,
    NotFound,
    Busy,
    InvalidUrl,
    Unsupported,
    NoCheckpoint,
    IdentityUnknown,
    ContentChanged,
    RangeUnavailable,
    ProbeFailed,
    CapabilityDenied
};

struct RefreshPlan {
    RefreshStatus status = RefreshStatus::Unsupported;
    FileInfo info;
    bool stream = false;
};

// Optional protocol-side validation. The provider must never write, retire
// or truncate an existing partial during this probe.
class ISourceRefreshProvider {
public:
    virtual ~ISourceRefreshProvider() = default;  // GCOVR_EXCL_LINE
    [[nodiscard]] virtual RefreshPlan validate_replacement(
        const std::string& previous_url, const std::string& replacement_url,
        const std::string& output_path, const DownloadOptions& sanitized_options,
        const std::string& confirmed_sha256, const std::string& previous_scope) = 0;
};

} // namespace falcon
