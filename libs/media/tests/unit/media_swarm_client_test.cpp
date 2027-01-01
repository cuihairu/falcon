/**
 * @file media_swarm_client_test.cpp
 * @brief MED-008 standalone Swarm client protocol and gating tests
 */

#include <falcon/media/media_swarm_client.hpp>

#include <openssl/evp.h>
#include <openssl/x509.h>

#include <gtest/gtest.h>

#include <functional>
#include <string>
#include <vector>

namespace falcon::media {
namespace {

constexpr std::uint64_t kNow = 1'700'000'000;
constexpr std::uint64_t kExpiry = 1'700'003'600;

std::string kShaA(64, 'a');
std::string kShaB(64, 'b');

std::vector<std::uint8_t> hex_bytes(const std::string& hex) {
    std::vector<std::uint8_t> out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        auto nibble = [](char c) -> std::uint8_t {
            if (c >= '0' && c <= '9') return static_cast<std::uint8_t>(c - '0');
            return static_cast<std::uint8_t>(c - 'a' + 10);
        };
        out.push_back(static_cast<std::uint8_t>((nibble(hex[i]) << 4) |
                                                nibble(hex[i + 1])));
    }
    return out;
}

bool verify_ed25519(const MediaSwarmIdentity& identity,
                    const std::string& payload,
                    const std::string& signature_hex) {
    const auto der = hex_bytes(identity.pubkey_hex);
    const auto sig = hex_bytes(signature_hex);
    if (der.empty() || sig.size() != 64) {
        return false;
    }
    const unsigned char* der_ptr = der.data();
    EVP_PKEY* pkey = d2i_PUBKEY(nullptr, &der_ptr, static_cast<long>(der.size()));
    if (pkey == nullptr) {
        return false;
    }
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    bool ok = false;
    if (ctx != nullptr &&
        EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1) {
        ok = EVP_DigestVerify(
                 ctx, sig.data(), sig.size(),
                 reinterpret_cast<const unsigned char*>(payload.data()),
                 payload.size()) == 1;
    }
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ok;
}

ContentManifest make_manifest() {
    ContentManifest manifest;
    manifest.issuer = "issuer-a";
    manifest.content_id = "content-a";
    manifest.version = 1;
    manifest.total_size = 8;
    manifest.expires_at_epoch = kExpiry;
    manifest.chunks = {{0, 0, 4, kShaA}, {1, 4, 4, kShaB}};
    return manifest;
}

struct ScriptedSwarm {
    MediaSwarmIdentity identity = generate_media_swarm_identity();
    std::vector<std::string> methods;
    std::vector<nlohmann::json> requests;
    std::function<void(const std::string&, const nlohmann::json&,
                       nlohmann::json&)>
        handler;
    bool transport_down = false;
    std::string raw_reply;

    MediaSwarmTransport transport() {
        return [this](const std::string& method,
                      const std::string& body) -> MediaSwarmReply {
            MediaSwarmReply reply;
            methods.push_back(method);
            if (transport_down) {
                reply.transport_error = "simulated disconnect";
                return reply;
            }
            if (!raw_reply.empty()) {
                reply.transport_ok = true;
                reply.http_status = 200;
                reply.body = raw_reply;
                return reply;
            }
            nlohmann::json envelope;
            try {
                envelope = nlohmann::json::parse(body);
            } catch (const std::exception&) {
                reply.transport_error = "bad request";
                return reply;
            }
            requests.push_back(envelope);
            const std::string m = envelope.at("method").get<std::string>();
            nlohmann::json response{{"jsonrpc", "2.0"},
                                    {"id", envelope.at("id")}};
            if (handler) {
                handler(m, envelope.at("params"), response);
            } else if (m == kMediaSwarmMethodRegister) {
                const auto& params = envelope.at("params");
                if (params.contains("challenge_sig")) {
                    nlohmann::json unsigned_params = params;
                    unsigned_params.erase("challenge_sig");
                    const std::string payload = media_swarm_signing_payload(
                        m, params.at("nonce").get<std::string>(),
                        unsigned_params.dump(-1, ' ', false));
                    EXPECT_TRUE(verify_ed25519(identity, payload,
                                               params.at("challenge_sig")));
                    response["result"] = {{"session", "s-test-1234"},
                                          {"heartbeat_interval_s", 30}};
                } else {
                    response["result"] = {{"challenge", "challenge-value"}};
                }
            } else {
                response["result"] = nlohmann::json::object();
            }
            reply.transport_ok = true;
            reply.http_status = 200;
            reply.body = response.dump();
            return reply;
        };
    }
};

void register_client(MediaSwarmClient& client, ScriptedSwarm& swarm) {
    (void)swarm;
    EXPECT_TRUE(client.register_session().ok());
    EXPECT_EQ(client.session(), "s-test-1234");
}

TEST(MediaSwarmClientTest, RegisterSessionUsesTwoStepChallengeAndSignature) {
    ScriptedSwarm swarm;
    ASSERT_TRUE(swarm.identity.valid());
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity,
                            swarm.transport());
    const auto err = client.register_session();
    EXPECT_TRUE(err.ok()) << err.message;
    EXPECT_EQ(client.registration_attempts(), 1);
    EXPECT_EQ(client.node_id(), swarm.identity.node_id);
    ASSERT_EQ(swarm.requests.size(), 2u);
    EXPECT_EQ(swarm.requests[0].at("method"), kMediaSwarmMethodRegister);
    EXPECT_EQ(swarm.requests[1].at("params").at("node_id"),
              swarm.identity.node_id);
    EXPECT_EQ(swarm.requests[1].at("params").at("pubkey"),
              swarm.identity.pubkey_hex);
    EXPECT_FALSE(swarm.requests[1].at("params").at("challenge_sig").get<std::string>().empty());
}

TEST(MediaSwarmClientTest, UnregisteredClientRejectsAllSessionCalls) {
    ScriptedSwarm swarm;
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity,
                            swarm.transport());
    EXPECT_EQ(client.heartbeat().code, kMediaSwarmNoSession);
    EXPECT_EQ(client.query_sources(kShaA).code, kMediaSwarmNoSession);
    EXPECT_EQ(client.retract_chunk(kShaA).code, kMediaSwarmNoSession);
    EXPECT_EQ(client.unsubscribe().code, kMediaSwarmNoSession);
    EXPECT_TRUE(swarm.methods.empty());
}

TEST(MediaSwarmClientTest, QueryRequiresHexDigestAndCarriesSession) {
    ScriptedSwarm swarm;
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity, swarm.transport());
    register_client(client, swarm);
    EXPECT_EQ(client.query_sources("not-hex").code, kMediaSwarmGateDenied);
    EXPECT_EQ(client.query_sources(std::string(63, 'a')).code,
              kMediaSwarmGateDenied);
    const std::size_t calls = swarm.methods.size();

    nlohmann::json result;
    EXPECT_TRUE(client.query_sources(kShaA, &result).ok());
    EXPECT_EQ(swarm.methods.size(), calls + 1);
    EXPECT_EQ(swarm.requests.back().at("method"), kMediaSwarmMethodQuery);
    EXPECT_EQ(swarm.requests.back().at("params").at("session"), "s-test-1234");
    EXPECT_EQ(swarm.requests.back().at("params").at("sha256"), kShaA);
}

TEST(MediaSwarmClientTest, AnnounceIsGatedByVerificationAndAuthorization) {
    ScriptedSwarm swarm;
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity, swarm.transport());
    register_client(client, swarm);
    const auto manifest = make_manifest();
    const std::size_t calls = swarm.methods.size();

    EXPECT_EQ(client.announce_chunk(manifest, 0, false, true, kNow).code,
              kMediaSwarmGateDenied);
    EXPECT_EQ(client.announce_chunk(manifest, 0, true, false, kNow).code,
              kMediaSwarmGateDenied);
    EXPECT_EQ(client.announce_chunk(manifest, 0, true, true, kExpiry + 1).code,
              kMediaSwarmGateDenied);
    EXPECT_EQ(client.announce_chunk(manifest, 99, true, true, kNow).code,
              kMediaSwarmGateDenied);
    EXPECT_EQ(swarm.methods.size(), calls);

    nlohmann::json result;
    EXPECT_TRUE(client.announce_chunk(manifest, 0, true, true, kNow, &result).ok());
    ASSERT_EQ(swarm.methods.size(), calls + 1);
    EXPECT_EQ(swarm.requests.back().at("method"), kMediaSwarmMethodAnnounce);
    const auto& params = swarm.requests.back().at("params");
    EXPECT_EQ(params.at("session"), "s-test-1234");
    EXPECT_EQ(params.at("resources").at(0).at("sha256"), kShaA);
    EXPECT_EQ(params.at("resources").at(0).at("size"), 4);
    nlohmann::json unsigned_params = params;
    unsigned_params.erase("sig");
    const std::string payload = media_swarm_signing_payload(
        kMediaSwarmMethodAnnounce, params.at("session").get<std::string>(),
        unsigned_params.dump(-1, ' ', false));
    EXPECT_TRUE(verify_ed25519(swarm.identity, payload,
                               params.at("sig").get<std::string>()));
}

TEST(MediaSwarmClientTest, ServerErrorsTransportFailuresAndBadJsonPropagate) {
    ScriptedSwarm swarm;
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity, swarm.transport());
    register_client(client, swarm);
    const auto manifest = make_manifest();

    swarm.handler = [](const std::string&, const nlohmann::json&,
                       nlohmann::json& response) {
        response["error"] = {{"code", -32005}, {"message", "signature rejected"}};
    };
    const auto denied =
        client.announce_chunk(manifest, 0, true, true, kNow);
    EXPECT_EQ(denied.code, -32005);
    EXPECT_EQ(denied.message, "signature rejected");
    EXPECT_EQ(denied.http_status, 200);

    swarm.transport_down = true;
    EXPECT_EQ(client.heartbeat().code, kMediaSwarmTransportError);
    swarm.transport_down = false;
    swarm.raw_reply = "not-json";
    EXPECT_EQ(client.heartbeat().code, kMediaSwarmParseError);
}

TEST(MediaSwarmClientTest, RetractAndUnsubscribeClearSession) {
    ScriptedSwarm swarm;
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity, swarm.transport());
    register_client(client, swarm);
    EXPECT_EQ(client.retract_chunk("bad").code, kMediaSwarmGateDenied);

    nlohmann::json result;
    EXPECT_TRUE(client.retract_chunk(kShaA, &result).ok());
    EXPECT_EQ(swarm.requests.back().at("method"), kMediaSwarmMethodRetract);
    EXPECT_EQ(swarm.requests.back().at("params").at("sha256s").at(0), kShaA);
    nlohmann::json unsigned_params = swarm.requests.back().at("params");
    unsigned_params.erase("sig");
    EXPECT_TRUE(verify_ed25519(
        swarm.identity,
        media_swarm_signing_payload(
            kMediaSwarmMethodRetract,
            unsigned_params.at("session").get<std::string>(),
            unsigned_params.dump(-1, ' ', false)),
        swarm.requests.back().at("params").at("sig").get<std::string>()));

    EXPECT_TRUE(client.unsubscribe().ok());
    EXPECT_EQ(swarm.requests.back().at("method"), kMediaSwarmMethodUnsubscribe);
    EXPECT_TRUE(client.session().empty());
    EXPECT_EQ(client.heartbeat().code, kMediaSwarmNoSession);
}

TEST(MediaSwarmClientTest, ExpiredSessionRecoversViaReRegistration) {
    ScriptedSwarm swarm;
    MediaSwarmClient client(MediaSwarmConfig{}, swarm.identity, swarm.transport());
    register_client(client, swarm);
    int heartbeats = 0;
    swarm.handler = [&](const std::string& method, const nlohmann::json& params,
                        nlohmann::json& response) {
        if (method == kMediaSwarmMethodHeartbeat && ++heartbeats == 1) {
            response["error"] = {{"code", kMediaSwarmUnknownSession},
                                 {"message", "unknown session"}};
        } else if (method == kMediaSwarmMethodRegister) {
            if (params.contains("challenge_sig")) {
                response["result"] = {{"session", "s-renewed"}};
            } else {
                response["result"] = {{"challenge", "challenge-2"}};
            }
        } else {
            response["result"] = nlohmann::json::object();
        }
    };
    EXPECT_EQ(client.heartbeat().code, kMediaSwarmUnknownSession);
    EXPECT_TRUE(client.register_session().ok());
    EXPECT_EQ(client.session(), "s-renewed");
    EXPECT_EQ(client.registration_attempts(), 2);
    EXPECT_TRUE(client.heartbeat().ok());
}

} // namespace
} // namespace falcon::media
