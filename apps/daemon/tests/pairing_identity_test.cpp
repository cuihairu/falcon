/**
 * @file pairing_identity_test.cpp
 * @brief DLC-107a: device identity via connects — restart-stable, rotated honestly
 */

#include "rpc/pairing_service.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>

namespace {

std::filesystem::path make_temp_root() {
    auto path = std::filesystem::temp_directory_path() /
        ("falcon-dlc107a-" + std::to_string(
            std::chrono::steady_clock::now().time_since_epoch().count()));
    std::filesystem::create_directories(path);
    return path;
}

TEST(PairingIdentity107a, RestartKeepsIdentityStable) {
    const auto root = make_temp_root();
    const auto store = root / "ledger.json";
    falcon::net::PairingIdentityKey first;
    {
        falcon::daemon::rpc::PairingService service(store.generic_string());
        first = service.identity_key();
    }
    // A fresh instance over the same store resolves the same public key.
    falcon::net::PairingIdentityKey second;
    {
        falcon::daemon::rpc::PairingService service(store.generic_string());
        second = service.identity_key();
    }
    EXPECT_EQ(first.public_key, second.public_key);
    EXPECT_EQ(first.secret_key, second.secret_key);
    EXPECT_FALSE(std::all_of(first.public_key.begin(), first.public_key.end(),
                             [](std::uint8_t b) { return b == 0; }))
        << "identity must be non-zero";
}

TEST(PairingIdentity107a, CorruptedIdentityFileRotates) {
    const auto root = make_temp_root();
    const auto store = root / "ledger.json";
    falcon::net::PairingIdentityKey first;
    {
        falcon::daemon::rpc::PairingService service(store.generic_string());
        first = service.identity_key();
    }
    // Corrupt the identity file; the next instance rotates to a new key.
    const auto identity_file = root / "ledger.json.identity";
    ASSERT_TRUE(std::filesystem::exists(identity_file));
    {
        std::ofstream out(identity_file, std::ios::trunc);
        out << "version=1\npublic_key=00\nsecret_key=00\n";
    }
    falcon::net::PairingIdentityKey second;
    {
        falcon::daemon::rpc::PairingService service(store.generic_string());
        second = service.identity_key();
    }
    EXPECT_NE(first.public_key, second.public_key)
        << "a corrupted identity file must rotate instead of failing closed";
}

} // namespace
