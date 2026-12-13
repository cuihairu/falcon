#include "device_transfer_service.hpp"

#include <cstdint>
#include <utility>

namespace falcon::desktop {
namespace {

QString string_field(const nlohmann::json& object, const char* key) {
    const auto field = object.find(key);
    if (field == object.end() || !field->is_string()) {
        return {};
    }
    return QString::fromStdString(field->get<std::string>());
}

std::uint64_t unsigned_field(const nlohmann::json& object, const char* key) {
    const auto field = object.find(key);
    if (field == object.end() || !field->is_number_integer()) {
        return 0;
    }
    if (field->is_number_unsigned()) {
        return field->get<std::uint64_t>();
    }
    const auto value = field->get<std::int64_t>();
    return value < 0 ? 0 : static_cast<std::uint64_t>(value);
}

} // namespace

QVector<DevicePickRow> DeviceTransferService::discover_devices(
    const falcon::daemon::rpc::JsonRpcClientConfig& config) {
    QVector<DevicePickRow> rows;
    falcon::daemon::rpc::JsonRpcClient client(config);
    falcon::daemon::rpc::JsonRpcError error;
    const auto status = client.call("falcon.connectionStatus",
                                    nlohmann::json::array(), &error);
    if (!status || !status->contains("devices") ||
        !status->at("devices").is_array()) {
        return rows;
    }

    for (const auto& device : (*status)["devices"]) {
        if (!device.is_object()) {
            continue;
        }
        DevicePickRow row;
        row.id = string_field(device, "id");
        row.name = string_field(device, "name");
        const auto check = client.call(
            "falcon.connectionCheck",
            nlohmann::json::array({row.id.toStdString()}), &error);
        if (check && check->is_object()) {
            row.online = string_field(*check, "state") == QStringLiteral("online");
            if (!row.online) {
                row.reason = string_field(*check, "detail");
            }
        } else {
            row.reason = QString::fromStdString(
                error.message.empty() ? "daemon unreachable" : error.message);
        }
        rows.push_back(std::move(row));
    }
    return rows;
}

DeviceTransferSubmitResult DeviceTransferService::submit(
    falcon::daemon::rpc::JsonRpcClientConfig config,
    const std::string& device_id, const std::string& file_path) {
    config.timeout_seconds = 15;
    falcon::daemon::rpc::JsonRpcClient client(std::move(config));
    DeviceTransferSubmitResult result;
    result.response = client.call(
        "falcon.transferSubmit",
        nlohmann::json::array({device_id, file_path}), &result.error);
    return result;
}

std::vector<DeviceTransferSnapshot> DeviceTransferService::list_transfers(
    const falcon::daemon::rpc::JsonRpcClientConfig& config) {
    std::vector<DeviceTransferSnapshot> rows;
    falcon::daemon::rpc::JsonRpcClient client(config);
    falcon::daemon::rpc::JsonRpcError error;
    const auto status = client.call("falcon.transferStatus",
                                    nlohmann::json::array(), &error);
    if (!status || !status->contains("transfers") ||
        !status->at("transfers").is_array()) {
        return rows;
    }
    for (const auto& transfer : (*status)["transfers"]) {
        if (!transfer.is_object()) {
            continue;
        }
        DeviceTransferSnapshot row;
        row.id = string_field(transfer, "id");
        row.device_id = string_field(transfer, "device_id");
        row.direction = string_field(transfer, "direction");
        row.name = string_field(transfer, "name");
        row.status = string_field(transfer, "status");
        row.reason = string_field(transfer, "reason");
        row.size = static_cast<quint64>(unsigned_field(transfer, "size"));
        row.transferred = static_cast<quint64>(
            unsigned_field(transfer, "transferred"));
        rows.push_back(std::move(row));
    }
    return rows;
}

void DeviceTransferService::cancel(
    const falcon::daemon::rpc::JsonRpcClientConfig& config,
    const std::string& transfer_id) {
    falcon::daemon::rpc::JsonRpcClient client(config);
    falcon::daemon::rpc::JsonRpcError error;
    (void)client.call("falcon.transferCancel",
                      nlohmann::json::array({transfer_id}), &error);
}

} // namespace falcon::desktop
