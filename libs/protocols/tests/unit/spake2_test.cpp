//! SPAKE2 (RFC 9382, ciphersuite P256-SHA256-HKDF-HMAC): the four
//! Appendix B test vectors pin the exact wire encoding, transcript and
//! key schedule; adversarial cases pin the §3.2 identity-element abort,
//! non-point rejection and the state machine guards.
//!
//! Vector hex values are copied verbatim from RFC 9382 Appendix B (same
//! source table the syncbond implementation is pinned against); do not
//! edit them by hand.

#include <falcon/protocols/net/spake2.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

using falcon::net::derive_spake2_w;
using falcon::net::Spake2Error;
using falcon::net::Spake2Initiator;
using falcon::net::Spake2Responder;
using falcon::net::Spake2Secrets;

std::vector<uint8_t> hex_bytes(const std::string& hex)
{
    std::vector<uint8_t> out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        out.push_back(static_cast<uint8_t>(std::stoul(hex.substr(i, 2), nullptr, 16)));
    }
    return out;
}

template <std::size_t N>
std::string to_hex(const std::array<uint8_t, N>& data)
{
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(N * 2);
    for (uint8_t b : data) {
        out += digits[b >> 4];
        out += digits[b & 0x0F];
    }
    return out;
}

std::string to_hex(const std::vector<uint8_t>& data)
{
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(data.size() * 2);
    for (uint8_t b : data) {
        out += digits[b >> 4];
        out += digits[b & 0x0F];
    }
    return out;
}

/// A 32-byte big-endian scalar hex value left-padded into the 64-byte
/// wide buffer the init_with_scalars seam takes (reduced mod the order).
std::array<uint8_t, 64> wide_scalar(const std::string& hex32)
{
    const std::vector<uint8_t> v = hex_bytes(hex32);
    EXPECT_EQ(v.size(), 32u);
    std::array<uint8_t, 64> out{};
    for (std::size_t i = 0; i < 32; ++i) {
        out[32 + i] = v[i];
    }
    return out;
}

struct Vector {
    const char* id_a;
    const char* id_b;
    const char* w;
    const char* x;
    const char* y;
    const char* p_a;
    const char* p_b;
    const char* tt;
    const char* hash_tt;
    const char* ke;
    const char* ka;
    const char* kc_a;
    const char* kc_b;
    const char* conf_a;
    const char* conf_b;
};

const Vector kVectors[] = {
    {
        "server", "client",
        "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f",
        "43dd0fd7215bdcb482879fca3220c6a968e66d70b1356cac18bb26c84a78d729",
        "dcb60106f276b02606d8ef0a328c02e4b629f84f89786af5befb0bc75b6e66be",
        "04a56fa807caaa53a4d28dbb9853b9815c61a411118a6fe516a8798434751470"
        "f9010153ac33d0d5f2047ffdb1a3e42c9b4e6be662766e1eeb4116988ede5f91"
        "2c",
        "0406557e482bd03097ad0cbaa5df82115460d951e3451962f1eaf4367a420676"
        "d09857ccbc522686c83d1852abfa8ed6e4a1155cf8f1543ceca528afb591a1e0"
        "b7",
        "06000000000000007365727665720600000000000000636c69656e7441000000"
        "0000000004a56fa807caaa53a4d28dbb9853b9815c61a411118a6fe516a87984"
        "34751470f9010153ac33d0d5f2047ffdb1a3e42c9b4e6be662766e1eeb411698"
        "8ede5f912c41000000000000000406557e482bd03097ad0cbaa5df82115460d9"
        "51e3451962f1eaf4367a420676d09857ccbc522686c83d1852abfa8ed6e4a115"
        "5cf8f1543ceca528afb591a1e0b741000000000000000412af7e897178506719"
        "13e6b469ace67bd90a4df8ce45c2af19010175e37eed69f75897996d539356e2"
        "fa6a406d528501f907e04d97515fbe83db277b715d332520000000000000002e"
        "e57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f",
        "0e0672dc86f8e45565d338b0540abe6915bdf72e2b35b5c9e5663168e960a91b",
        "0e0672dc86f8e45565d338b0540abe69",
        "15bdf72e2b35b5c9e5663168e960a91b",
        "00c12546835755c86d8c0db7851ae86f",
        "a9fa3406c3b781b93d804485430ca27a",
        "58ad4aa88e0b60d5061eb6b5dd93e80d9c4f00d127c65b3b35b1b5281fee38f0",
        "d3e2e547f1ae04f2dbdbf0fc4b79f8ecff2dff314b5d32fe9fcef2fb26dc459b",
    },
    {
        "", "client",
        "0548d8729f730589e579b0475a582c1608138ddf7054b73b5381c7e883e2efae",
        "403abbe3b1b4b9ba17e3032849759d723939a27a27b9d921c500edde18ed654b",
        "903023b6598908936ea7c929bd761af6039577a9c3f9581064187c3049d87065",
        "04a897b769e681c62ac1c2357319a3d363f610839c4477720d24cbe32f5fd85f"
        "44fb92ba966578c1b712be6962498834078262caa5b441ecfa9d4a9485720e91"
        "8a",
        "04e0f816fd1c35e22065d5556215c097e799390d16661c386e0ecc84593974a6"
        "1b881a8c82327687d0501862970c64565560cb5671f696048050ca66ca5f8cc7"
        "fc",
        "00000000000000000600000000000000636c69656e74410000000000000004a8"
        "97b769e681c62ac1c2357319a3d363f610839c4477720d24cbe32f5fd85f44fb"
        "92ba966578c1b712be6962498834078262caa5b441ecfa9d4a9485720e918a41"
        "0000000000000004e0f816fd1c35e22065d5556215c097e799390d16661c386e"
        "0ecc84593974a61b881a8c82327687d0501862970c64565560cb5671f6960480"
        "50ca66ca5f8cc7fc4100000000000000048f83ec9f6e4f87cc6f9dc740bdc276"
        "9725f923364f01c84148c049a39a735ebda82eac03e00112fd6a5710682767cf"
        "f5361f7e819e53d8d3c3a2922e0d837aa620000000000000000548d8729f7305"
        "89e579b0475a582c1608138ddf7054b73b5381c7e883e2efae",
        "642f05c473c2cd79909f9a841e2f30a70bf89b18180af97353ba198789c2b963",
        "642f05c473c2cd79909f9a841e2f30a7",
        "0bf89b18180af97353ba198789c2b963",
        "c6be376fc7cd1301fd0a13adf3e7bffd",
        "b7243f4ae60440a49b3f8cab3c1fba07",
        "47d29e6666af1b7dd450d571233085d7a9866e4d49d2645e2df975489521232b",
        "3313c5cefc361d27fb16847a91c2a73b766ffa90a4839122a9b70a2f6bd1d6df",
    },
    {
        "server", "",
        "626e0cdc7b14c9db3e52a0b1b3a768c98e37852d5db30febe0497b14eae8c254",
        "07adb3db6bc623d3399726bfdbfd3d15a58ea776ab8a308b00392621291f9633",
        "b6a4fc8dbb629d4ba51d6f91ed1532cf87adec98f25dd153a75accafafedec16",
        "04f88fb71c99bfffaea370966b7eb99cd4be0ff1a7d335caac4211c4afd855e2"
        "e15a873b298503ad8ba1d9cbb9a392d2ba309b48bfd7879aefd0f2cea6009763"
        "b0",
        "040c269d6be017dccb15182ac6bfcd9e2a14de019dd587eaf4bdfd353f031101"
        "e7cca177f8eb362a6e83e7d5e729c0732e1b528879c086f39ba0f31a9661bd34"
        "db",
        "06000000000000007365727665720000000000000000410000000000000004f8"
        "8fb71c99bfffaea370966b7eb99cd4be0ff1a7d335caac4211c4afd855e2e15a"
        "873b298503ad8ba1d9cbb9a392d2ba309b48bfd7879aefd0f2cea6009763b041"
        "00000000000000040c269d6be017dccb15182ac6bfcd9e2a14de019dd587eaf4"
        "bdfd353f031101e7cca177f8eb362a6e83e7d5e729c0732e1b528879c086f39b"
        "a0f31a9661bd34db41000000000000000445ee233b8ecb51ebd6e7da3f307e88"
        "a1616bae2166121221fdc0dadb986afaf3ec8a988dc9c626fa3b99f58a7ca7c9"
        "b844bb3e8dd9554aafc5b53813504c1cbe2000000000000000626e0cdc7b14c9"
        "db3e52a0b1b3a768c98e37852d5db30febe0497b14eae8c254",
        "005184ff460da2ce59062c87733c299c3521297d736598fc0a1127600efa1afb",
        "005184ff460da2ce59062c87733c299c",
        "3521297d736598fc0a1127600efa1afb",
        "f3da53604f0aeecea5a33be7bddf6edf",
        "9e3f86848736f159bd92b6e107ec6799",
        "bc9f9bbe99f26d0b2260e6456e05a86196a3307ec6663a18bf6ac825736533b2",
        "c2370e1bf813b086dff0d834e74425a06e6390f48f5411900276dcccc5a297ec",
    },
    {
        "", "",
        "7bf46c454b4c1b25799527d896508afd5fc62ef4ec59db1efb49113063d70cca",
        "8cef65df64bb2d0f83540c53632de911b5b24b3eab6cc74a97609fd659e95473",
        "d7a66f64074a84652d8d623a92e20c9675c61cb5b4f6a0063e4648a2fdc02d53",
        "04a65b367a3f613cf9f0654b1b28a1e3a8a40387956c8ba6063e8658563890f4"
        "6ca1ef6a676598889fc28de2950ab8120b79a5ef1ea4c9f44bc98f585634b46d"
        "66",
        "04589f13218822710d98d8b2123a079041052d9941b9cf88c6617ddb2fcc0494"
        "662eea8ba6b64692dc318250030c6af045cb738bc81ba35b043c3dcb46adf6f5"
        "8d",
        "00000000000000000000000000000000410000000000000004a65b367a3f613c"
        "f9f0654b1b28a1e3a8a40387956c8ba6063e8658563890f46ca1ef6a67659888"
        "9fc28de2950ab8120b79a5ef1ea4c9f44bc98f585634b46d6641000000000000"
        "0004589f13218822710d98d8b2123a079041052d9941b9cf88c6617ddb2fcc04"
        "94662eea8ba6b64692dc318250030c6af045cb738bc81ba35b043c3dcb46adf6"
        "f58d4100000000000000041a3c03d51b452537ca2a1fea6110353c6d5ed483c4"
        "f0f86f4492ca3f378d40a994b4477f93c64d928edbbcd3e85a7c709b7ea73ee9"
        "7986ce3d1438e13554377220000000000000007bf46c454b4c1b25799527d896"
        "508afd5fc62ef4ec59db1efb49113063d70cca",
        "fc6374762ba5cf11f4b2caa08b2cd1b9907ae0e26e8d6234318d91583cd74c86",
        "fc6374762ba5cf11f4b2caa08b2cd1b9",
        "907ae0e26e8d6234318d91583cd74c86",
        "5dbd2f477166b7fb6d61febbd77a5563",
        "7689b4654407a5faeffdc8f18359d8a3",
        "dfb4db8d48ae5a675963ea5e6c19d98d4ea028d8e898dad96ea19a80ade95dca",
        "d0f0609d1613138d354f7e95f19fb556bf52d751947241e8c7118df5ef0ae175",
    },
};

void check_key_schedule(const Spake2Secrets& secrets, const Vector& v,
                        bool initiator_side)
{
    EXPECT_EQ(to_hex(secrets.session_key), v.ke) << (initiator_side ? "A" : "B") << " Ke";
    EXPECT_EQ(to_hex(secrets.mac_key), v.ka) << (initiator_side ? "A" : "B") << " Ka";
    EXPECT_EQ(to_hex(secrets.transcript_hash), v.hash_tt)
        << (initiator_side ? "A" : "B") << " Hash(TT)";
    if (initiator_side) {
        EXPECT_EQ(to_hex(secrets.confirm_key_self), v.kc_a) << "A KcA";
        EXPECT_EQ(to_hex(secrets.confirm_key_peer), v.kc_b) << "A KcB";
    } else {
        EXPECT_EQ(to_hex(secrets.confirm_key_self), v.kc_b) << "B KcB";
        EXPECT_EQ(to_hex(secrets.confirm_key_peer), v.kc_a) << "B KcA";
    }
}

void run_vector(const Vector& v)
{
    std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_a{};
    std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_b{};
    std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> c_a{};
    std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> c_b{};
    Spake2Secrets secrets_a;
    Spake2Secrets secrets_b;

    Spake2Initiator a;
    Spake2Responder b;
    ASSERT_TRUE(a.init_with_scalars(wide_scalar(v.w), wide_scalar(v.x), v.id_a, v.id_b));
    ASSERT_TRUE(b.init_with_scalars(wide_scalar(v.w), wide_scalar(v.y), v.id_a, v.id_b));

    ASSERT_TRUE(a.generate_share(p_a));
    EXPECT_EQ(to_hex(p_a), v.p_a) << "pA";

    const Spake2Error eb = b.process_peer_share(
        std::vector<uint8_t>(p_a.begin(), p_a.end()), p_b, secrets_b, c_b);
    ASSERT_EQ(eb, Spake2Error::kOk) << "responder intro";
    EXPECT_EQ(to_hex(p_b), v.p_b) << "pB";
    EXPECT_EQ(to_hex(secrets_b.transcript), v.tt) << "TT";
    check_key_schedule(secrets_b, v, false);

    const Spake2Error ea = a.process_peer_share(
        std::vector<uint8_t>(p_b.begin(), p_b.end()), secrets_a, c_a);
    ASSERT_EQ(ea, Spake2Error::kOk) << "initiator finish";
    EXPECT_EQ(to_hex(c_a), v.conf_a) << "cA";
    EXPECT_EQ(to_hex(c_b), v.conf_b) << "cB";
    check_key_schedule(secrets_a, v, true);

    EXPECT_EQ(a.verify_peer_confirmation(secrets_a, c_b), Spake2Error::kOk) << "A checks cB";
    EXPECT_EQ(b.verify_peer_confirmation(secrets_b, c_a), Spake2Error::kOk) << "B checks cA";

    EXPECT_EQ(secrets_a.session_key, secrets_b.session_key) << "Ke equality";
    EXPECT_EQ(secrets_a.transcript, secrets_b.transcript) << "TT equality";
}

TEST(Spake2Test, Rfc9382Vector1ServerClient)
{
    run_vector(kVectors[0]);
}

TEST(Spake2Test, Rfc9382Vector2EmptyClient)
{
    run_vector(kVectors[1]);
}

TEST(Spake2Test, Rfc9382Vector3ServerEmpty)
{
    run_vector(kVectors[2]);
}

TEST(Spake2Test, Rfc9382Vector4BothIdentitiesEmpty)
{
    run_vector(kVectors[3]);
}

// Peer share that is not a valid SEC1 P-256 point must be refused before
// any key material exists (kInvalidPoint).
TEST(Spake2Test, RejectShareThatIsNotACurvePoint)
{
    const std::array<uint8_t, 64> w = wide_scalar(
        "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f");
    Spake2Initiator a;
    Spake2Responder b;
    ASSERT_TRUE(a.init_with_scalars(w, wide_scalar(
        "43dd0fd7215bdcb482879fca3220c6a968e66d70b1356cac18bb26c84a78d729")));
    ASSERT_TRUE(b.init_with_scalars(w, wide_scalar(
        "dcb60106f276b02606d8ef0a328c02e4b629f84f89786af5befb0bc75b6e66be")));

    std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_a{};
    ASSERT_TRUE(a.generate_share(p_a));

    // 0x00 prefix is not a valid SEC1 encoding; same length as a real share
    std::vector<uint8_t> bad(falcon::net::kSpake2ShareBytes, 0x00);
    std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_b{};
    Spake2Secrets secrets;
    std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> confirm{};
    EXPECT_EQ(b.process_peer_share(bad, p_b, secrets, confirm),
              Spake2Error::kInvalidPoint);

    // A truncated share is equally invalid
    bad.resize(33);
    EXPECT_EQ(b.process_peer_share(bad, p_b, secrets, confirm),
              Spake2Error::kInvalidPoint);
}

// RFC 9382 §3.2: a party that knows w can craft a share that collapses the
// shared point to the identity element (x ≡ 0 makes K = 0·(pB − w·N) = O).
// Both roles must abort instead of deriving keys from a known point.
TEST(Spake2Test, IdentityElementSharedSecretAborts)
{
    const std::array<uint8_t, 64> w = wide_scalar(
        "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f");
    const std::array<uint8_t, 64> zero_scalar{}; // reduces to 0 mod the order
    const std::array<uint8_t, 64> x = wide_scalar(
        "43dd0fd7215bdcb482879fca3220c6a968e66d70b1356cac18bb26c84a78d729");

    // Initiator-side collapse: x ≡ 0 makes K = 0·(pB − w·N) = O. The peer
    // share only needs to be a well-formed point for the initiator to reach
    // the shared-point computation, so it comes from a separate honest pair
    // (a malicious peer could produce exactly such a share knowing w).
    {
        Spake2Initiator a;
        ASSERT_TRUE(a.init_with_scalars(w, zero_scalar));
        std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_a{};
        ASSERT_TRUE(a.generate_share(p_a)) << "x = 0 still yields pA = w·M";
        std::array<uint8_t, falcon::net::kSpake2ShareBytes> well_formed{};
        {
            Spake2Initiator honest;
            ASSERT_TRUE(honest.init_with_scalars(w, x));
            ASSERT_TRUE(honest.generate_share(well_formed));
        }
        Spake2Secrets secrets_a;
        std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> c_a{};
        EXPECT_EQ(a.process_peer_share(
                      std::vector<uint8_t>(well_formed.begin(), well_formed.end()),
                      secrets_a, c_a),
                  Spake2Error::kIdentitySharedSecret);
    }

    // Responder-side collapse: honest pA, y ≡ 0
    {
        Spake2Initiator a;
        Spake2Responder b;
        ASSERT_TRUE(a.init_with_scalars(w, x));
        ASSERT_TRUE(b.init_with_scalars(w, zero_scalar));
        std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_a{};
        ASSERT_TRUE(a.generate_share(p_a));
        std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_b{};
        Spake2Secrets secrets_b;
        std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> c_b{};
        EXPECT_EQ(b.process_peer_share(std::vector<uint8_t>(p_a.begin(), p_a.end()),
                                       p_b, secrets_b, c_b),
                  Spake2Error::kIdentitySharedSecret);
    }
}

// State machine guards: share generation is one-shot, pB before pA is a
// state error, and nothing is accepted after completion.
TEST(Spake2Test, StateMachineGuards)
{
    const std::array<uint8_t, 64> w = wide_scalar(
        "2ee57912099d31560b3a44b1184b9b4866e904c49d12ac5042c97dca461b1a5f");
    const std::array<uint8_t, 64> x = wide_scalar(
        "43dd0fd7215bdcb482879fca3220c6a968e66d70b1356cac18bb26c84a78d729");
    const std::array<uint8_t, 64> y = wide_scalar(
        "dcb60106f276b02606d8ef0a328c02e4b629f84f89786af5befb0bc75b6e66be");

    Spake2Initiator a;
    Spake2Responder b;
    ASSERT_TRUE(a.init_with_scalars(w, x));
    ASSERT_TRUE(b.init_with_scalars(w, y));

    std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_a{};
    Spake2Secrets secrets_a;
    std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> c_a{};

    // pB before the local share exists
    std::vector<uint8_t> bogus(falcon::net::kSpake2ShareBytes, 0x04);
    bogus[0] = 0x04;
    EXPECT_EQ(a.process_peer_share(bogus, secrets_a, c_a),
              Spake2Error::kMissingLocalShare);

    ASSERT_TRUE(a.generate_share(p_a));
    EXPECT_FALSE(a.generate_share(p_a)) << "share generation is one-shot";

    std::array<uint8_t, falcon::net::kSpake2ShareBytes> p_b{};
    Spake2Secrets secrets_b;
    std::array<uint8_t, falcon::net::kSpake2ConfirmBytes> c_b{};
    ASSERT_EQ(b.process_peer_share(std::vector<uint8_t>(p_a.begin(), p_a.end()),
                                   p_b, secrets_b, c_b),
              Spake2Error::kOk);
    // Responder is one-shot on pA too
    EXPECT_EQ(b.process_peer_share(std::vector<uint8_t>(p_a.begin(), p_a.end()),
                                   p_b, secrets_b, c_b),
              Spake2Error::kStateError);

    ASSERT_EQ(a.process_peer_share(std::vector<uint8_t>(p_b.begin(), p_b.end()),
                                   secrets_a, c_a),
              Spake2Error::kOk);
    // Finished initiator refuses further shares
    EXPECT_EQ(a.process_peer_share(std::vector<uint8_t>(p_b.begin(), p_b.end()),
                                   secrets_a, c_a),
              Spake2Error::kStateError);
}

// scrypt stretching: deterministic for the same password, domain separated
// across different passwords.
TEST(Spake2Test, DerivedWIsDeterministicAndPasswordBound)
{
    const std::vector<uint8_t> code = {'F', 'L', 'C', 'N', '-', 'A', 'B', '2', '3', '4'};
    std::array<uint8_t, 64> w1{};
    std::array<uint8_t, 64> w2{};
    std::array<uint8_t, 64> w_other{};
    ASSERT_TRUE(derive_spake2_w(code, w1));
    ASSERT_TRUE(derive_spake2_w(code, w2));
    ASSERT_TRUE(derive_spake2_w(std::vector<uint8_t>(code.begin(), code.end() - 1), w_other));
    EXPECT_EQ(w1, w2) << "same code stretches to the same w";
    EXPECT_NE(w1, w_other) << "different codes stretch to different w";
}

} // namespace
