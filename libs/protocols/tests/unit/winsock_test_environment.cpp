/**
 * @file winsock_test_environment.cpp
 * @brief Initialize WinSock before gtest_main runs socket-based protocol tests.
 */
#ifdef _WIN32

#include <winsock2.h>
#include <gtest/gtest.h>

namespace {

class WinSockEnvironment final : public ::testing::Environment {
public:
    void SetUp() override
    {
        WSADATA data{};
        const int result = WSAStartup(MAKEWORD(2, 2), &data);
        if (result != 0) {
            ADD_FAILURE() << "WSAStartup failed with code " << result;
        }
    }

    void TearDown() override { WSACleanup(); }
};

// Static registration runs before gtest_main's main().
::testing::Environment* const kWinSockTestEnvironment =
    ::testing::AddGlobalTestEnvironment(new WinSockEnvironment);

} // namespace

#endif
