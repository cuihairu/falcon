/**
 * @file connection_fallback_test.cpp
 * @brief DLC-107c: NAT fallback via connects — relay on direct failure, no
 *        active channel left after removal
 */

#include "rpc/device_connection_service.hpp"
#include "rpc/pairing_service.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>

namespace {

using json = nlohmann::json;

std::filesystem::path make_temp_root() {
    auto path = std::filesystem::temp_directory_path() /
        ("falcon-dlc107c-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
    return path;
}

nlohmann::json rpc_outcome_json(const falcon::daemon::rpc::RpcDispatchOutcome& outcome) {
    if (const auto* value = std::get_if<nlohmann::json>(&outcome)) return *value;
    const auto& failure = std::get<falcon::daemon::rpc::RpcDispatchFailure>(outcome);
    return nlohmann::json{{"error", {{"code", failure.code}, {"message", failure.message}}}};
}

// Simulated direct failure: the unbound loopback port times out, and with a
// relay channel in place the connector keeps the device online over relay.
TEST(ConnectionFallback107c, DirectFailureFallsBackToRelay) {
    const auto root = make_temp_root();
    falcon::daemon::rpc::PairingService pairing((root / "ledger.json").generic_string());
    std::int64_t now = 1000;
    json started = rpc_outcome_json(pairing.start_pairing(nlohmann::json::array()));
    ASSERT_TRUE(started.contains("code"));
    json confirmed = rpc_outcome_json(pairing.confirm_pairing(
        nlohmann::json::array({started["code"], "书房笔记本", "dev1"})));
    ASSERT_TRUE(confirmed.contains("paired"));
    falcon::daemon::rpc::DeviceConnectionService service(
        [now] { return now; }, /*stale_seconds=*/600);
    service.set_pairing_service(&pairing);

    // Register the device and bring its relay channel up.
    falcon::daemon::rpc::ChannelObservation relay;
    relay.reachable = true;
    relay.using_relay = true;
    relay.at = 1000;
    service.report_channel("dev1", relay);
    json status = rpc_outcome_json(service.connection_status(nlohmann::json::array()));
    ASSERT_EQ(status["devices"][0]["state"], "online");
    ASSERT_EQ(status["devices"][0]["path"], "relay");

    // Direct probe against a dead port: the fallback keeps the relay path.
    json probed = rpc_outcome_json(service.probe_device(
        nlohmann::json::array({"dev1", "127.0.0.1", "1"})));
    EXPECT_EQ(probed["state"], "online") << probed.dump();
    EXPECT_EQ(probed["path"], "relay") << probed.dump();
}

// Cancelling (removing) a device must not leave an active channel behind.
TEST(ConnectionFallback107c, RemovalLeavesNoActiveChannel) {
    const auto root = make_temp_root();
    falcon::daemon::rpc::PairingService pairing((root / "ledger.json").generic_string());
    std::int64_t now = 1000;
    json started = rpc_outcome_json(pairing.start_pairing(nlohmann::json::array()));
    ASSERT_TRUE(started.contains("code"));
    json confirmed = rpc_outcome_json(pairing.confirm_pairing(
        nlohmann::json::array({started["code"], "书房笔记本", "dev1"})));
    ASSERT_TRUE(confirmed.contains("paired"));
    falcon::daemon::rpc::DeviceConnectionService service(
        [&now] { return now; }, /*stale_seconds=*/600);
    service.set_pairing_service(&pairing);

    falcon::daemon::rpc::ChannelObservation relay;
    relay.reachable = true;
    relay.using_relay = true;
    relay.at = 1000;
    service.report_channel("dev1", relay);
    json status = rpc_outcome_json(service.connection_status(nlohmann::json::array()));
    ASSERT_EQ(status["devices"][0]["state"], "online");

    json removed = rpc_outcome_json(pairing.remove_device(nlohmann::json::array({"dev1"})));
    (void)removed;
    status = rpc_outcome_json(service.connection_status(nlohmann::json::array()));
    for (const auto& entry : status["devices"]) {
        EXPECT_NE(entry["state"], "online") << entry.dump();
        EXPECT_TRUE(entry["path"].is_null() || entry["path"].empty()
                    || entry["path"] == "")
            << "no active channel may remain after removal: " << entry.dump();
    }
}

} // namespace
