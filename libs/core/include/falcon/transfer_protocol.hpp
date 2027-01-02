#pragma once

#include <falcon/download_options.hpp>
#include <falcon/transfer_session.hpp>
#include <falcon/types.hpp>

#include <memory>
#include <string>
#include <vector>

namespace falcon {

/// Extension point for protocols implemented with attempt-scoped sessions.
/// Implementations do not need to inherit the legacy task/listener handler API.
class ITransferProtocol {
public:
    virtual ~ITransferProtocol() = default;  // GCOVR_EXCL_LINE

    [[nodiscard]] virtual std::string protocol_name() const = 0;
    [[nodiscard]] virtual std::vector<std::string> supported_schemes() const = 0;
    [[nodiscard]] virtual bool can_handle(const std::string& url) const = 0;
    [[nodiscard]] virtual FileInfo get_file_info(
        const std::string& url, const DownloadOptions& options) = 0;
    [[nodiscard]] virtual std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) = 0;
};

}  // namespace falcon
