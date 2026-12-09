/// @file account_jwt_test.cpp
/// @brief RS256 PEM key loading from files (daemon start path, §5 config)
///
/// An RS256 install hands the issuer two PEM file paths; a loaded key must
/// issue a token its own public key verifies.
/// @author Falcon Team
/// @date 2026-12-09

#include "jwt.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using namespace falcon::accountd;

namespace {

class JwtPemTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        dir_ = fs::temp_directory_path() /
               ("falcon-accountd-jwt-" +
                std::to_string(::testing::UnitTest::GetInstance()->random_seed()) +
                "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this)));
        fs::create_directories(dir_);
    }

    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dir_, ec);
    }

    std::string write(const std::string& name, const std::string& pem)
    {
        const fs::path p = dir_ / name;
        std::ofstream f(p, std::ios::binary | std::ios::trunc);
        f << pem;
        f.close();
        return p.string();
    }

    fs::path dir_;
};

} // namespace

TEST_F(JwtPemTest, LoadsFilesAndIssuesVerifiableToken)
{
    const auto [priv_pem, pub_pem] = JwtIssuer::generate_rsa_pem(2048);
    const std::string priv_path = write("private.pem", priv_pem);
    const std::string pub_path = write("public.pem", pub_pem);

    auto issuer = JwtIssuer::make_rs256_from_pem(priv_path, pub_path);
    ASSERT_NE(issuer, nullptr);
    EXPECT_EQ(issuer->alg(), JwtIssuer::Alg::RS256);

    JwtClaims claims;
    claims.user_id = 7;
    claims.falcon_id = "F-TEST";
    claims.session_id = 3;
    claims.issued_at = 1'700'000'000;
    claims.expires_at = 1'700'000'900;
    const std::string token = issuer->issue(claims);

    const JwtClaims back = issuer->verify(token, 1'700'000'100);
    EXPECT_EQ(back.user_id, claims.user_id);
    EXPECT_EQ(back.falcon_id, claims.falcon_id);
    EXPECT_EQ(back.session_id, claims.session_id);
}

TEST_F(JwtPemTest, MissingKeyFileThrows)
{
    const auto [priv_pem, pub_pem] = JwtIssuer::generate_rsa_pem(2048);
    const std::string priv_path = write("private.pem", priv_pem);
    EXPECT_THROW(JwtIssuer::make_rs256_from_pem(priv_path,
                                                (dir_ / "absent.pem").string()),
                 std::runtime_error);
}

TEST_F(JwtPemTest, GarbagePemThrows)
{
    const std::string bad = write("bad.pem", "not a pem");
    EXPECT_THROW(JwtIssuer::make_rs256_from_pem(bad, bad), std::runtime_error);
}
