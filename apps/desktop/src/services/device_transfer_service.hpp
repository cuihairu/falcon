#pragma once

#include "device_transfer_types.hpp"

#include <rpc/json_rpc_client.hpp>

#include <nlohmann/json.hpp>

#include <optional>
#include <string>
#include <vector>

namespace falcon::desktop {

struct DeviceTransferSubmitResult {
    std::optional<nlohmann::json> response;
    falcon::daemon::rpc::JsonRpcError error;
};

/// Synchronous device transfer RPC operations. Call from a worker thread.
class DeviceTransferService final {
public:
    static QVector<DevicePickRow> discover_devices(
        const falcon::daemon::rpc::JsonRpcClientConfig& config);
    static DeviceTransferSubmitResult submit(
        falcon::daemon::rpc::JsonRpcClientConfig config,
        const std::string& device_id, const std::string& file_path);
    static std::vector<DeviceTransferSnapshot> list_transfers(
        const falcon::daemon::rpc::JsonRpcClientConfig& config);
    static void cancel(
        const falcon::daemon::rpc::JsonRpcClientConfig& config,
        const std::string& transfer_id);
};

} // namespace falcon::desktop
