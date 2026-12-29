#!/usr/bin/env python3
"""MED-008: standalone media Swarm client boundary + independent-host runtime.

Modes:
  --self-test                              checker allow/forbid unit tests
  --check --repo <root>                    static boundary and wire parity
  --runtime --repo <root> --install-prefix <prefix> --build-dir <dir>
                                           build an out-of-tree consumer linking
                                           only Falcon::media_swarm_client and
                                           exercise it against a loopback HTTP
                                           rendezvous mock with real Ed25519
                                           signature verification
"""
import argparse
import hashlib
import http.server
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

SWARM_FILES = (
    "libs/media/include/falcon/media/media_swarm_client.hpp",
    "libs/media/src/media_swarm_client.cpp",
    "libs/media/include/falcon/media/media_swarm_transport.hpp",
    "libs/media/src/media_swarm_curl_transport.cpp",
    "libs/media/include/falcon/media/partial_share_manager.hpp",
    "libs/media/src/partial_share_manager.cpp",
    "libs/media/include/falcon/media/http_range_session.hpp",
    "libs/media/src/http_range_session.cpp",
)
FORBIDDEN_TOKENS = (
    "falcon/daemon/", "falcon/http/", "falcon/rpc/", "falcon/drives/",
    "falcon_connects/", "apps/swarmd", "apps/daemon", "falcon_ws_protocol",
    "falcon_daemon_core", "Falcon::core", "QObject", "QWidget",
)
WIRE_METHODS = (
    "falcon.swarm.register", "falcon.swarm.heartbeat", "falcon.swarm.announce",
    "falcon.swarm.retract", "falcon.swarm.query", "falcon.swarm.unsubscribe",
)
LINK_FORBIDDEN = (
    "falcon_core", "falcon_daemon", "falcon_ws_protocol", "falcon_swarm_",
    "Qt6", "falcon-desktop", "falcon_connects",
)

CONSUMER_CMAKE = """cmake_minimum_required(VERSION 3.15)
project(media_swarm_standalone LANGUAGES CXX)
find_package(Falcon CONFIG REQUIRED)
add_executable(media_swarm_standalone main.cpp)
target_link_libraries(media_swarm_standalone PRIVATE Falcon::media_swarm_client)
target_compile_features(media_swarm_standalone PRIVATE cxx_std_17)
if(MSVC)
    target_compile_options(media_swarm_standalone PRIVATE /utf-8)
endif()
"""

CONSUMER_CPP = r"""#include <falcon/media/chunk_verifier.hpp>
#include <falcon/media/content_manifest.hpp>
#include <falcon/media/http_range_session.hpp>
#include <falcon/media/media_access_policy.hpp>
#include <falcon/media/media_swarm_client.hpp>
#include <falcon/media/media_swarm_transport.hpp>
#include <falcon/media/partial_share_manager.hpp>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 2) return 2;
    using namespace falcon::media;
    MediaSwarmCurlOptions opt;
    opt.base_url = argv[1];
    const auto transport = make_curl_media_swarm_transport(opt);
    const auto identity = generate_media_swarm_identity();
    if (!identity.valid()) return 3;
    MediaSwarmClient client(MediaSwarmConfig{}, identity, transport);
    if (!client.register_session().ok()) return 4;
    if (client.session() != "s-standalone") return 5;

    const std::string digest =
        "88d4266fd4e6338d13b845fcf289579d209c897823b9217da3e161936f031589";
    nlohmann::json result;
    if (!client.query_sources(digest, &result).ok()) return 6;

    ContentManifest manifest;
    manifest.issuer = "issuer";
    manifest.content_id = "standalone-content";
    manifest.version = 1;
    manifest.total_size = 4;
    manifest.expires_at_epoch = 1'800'000'000;
    manifest.chunks = {{0, 0, 4, digest}};
    constexpr std::uint64_t kNow = 1'700'000'000;

    int denied = 0;
    if (client.announce_chunk(manifest, 0, false, true, kNow).code !=
        kMediaSwarmGateDenied) return 7;
    ++denied;
    if (client.announce_chunk(manifest, 0, true, false, kNow).code !=
        kMediaSwarmGateDenied) return 8;
    ++denied;
    if (client.announce_chunk(manifest, 0, true, true, 1'900'000'000).code !=
        kMediaSwarmGateDenied) return 9;
    ++denied;
    if (client.announce_chunk(manifest, 1, true, true, kNow).code !=
        kMediaSwarmGateDenied) return 10;
    ++denied;

    result = nlohmann::json::object();
    if (!client.announce_chunk(manifest, 0, true, true, kNow, &result).ok()) return 11;
    if (result.value("accepted", 0) != 1) return 12;
    result = nlohmann::json::object();
    if (!client.retract_chunk(digest, &result).ok()) return 13;
    if (result.value("removed", 0) != 1) return 14;

    // MED-009: verified + authorized partial range, retracted on eviction.
    // Only chunk 0 of the 8-byte manifest is verified/announced: a partial range.
    const ContentManifest partial = manifest;
    ChunkVerifier verifier({"origin"});
    ChunkSubmission submission;
    submission.content_id = partial.content_id;
    submission.version = partial.version;
    submission.chunk_index = 0;
    submission.offset = 0;
    submission.source_id = "origin";
    submission.bytes = {'a', 'b', 'c', 'd'};
    if (!verifier.submit(partial, submission, kNow).ok()) return 15;
    MediaAccessRegistry access;
    const MediaIdentity media_identity{"tenant", "account", "app"};
    if (!access.grant(media_identity,
                      {"standalone-content", true, false, true,
                       partial.expires_at_epoch})) return 16;
    PartialShareManager manager(client);
    const auto decision = manager.announce_range(partial, 0, media_identity,
                                                 verifier, access, kNow);
    if (!decision.ok()) return 17;
    if (manager.evict_oldest(1) != 1) return 18;
    if (!manager.active_ranges().empty()) return 19;
    if (manager.retracted_count() != 1) return 20;

    // MED-012: HEAD, Range/206, 416 and session expiry against loopback proxy.
    MediaHttpSessionConfig http_cfg;
    http_cfg.base_url = argv[1];
    http_cfg.session_id = "media-session-1";
    MediaHttpRangeSession session(http_cfg);
    const auto head = session.head();
    if (!head.ok() || head.total_size != 4096 || !head.accept_ranges ||
        head.etag != "media-etag-1") {
        std::cerr << "HEAD diag: status=" << head.status_code
                  << " size=" << head.total_size
                  << " accept_ranges=" << head.accept_ranges
                  << " etag=" << head.etag
                  << " reason=" << head.reason << "\n";
        return 21;
    }
    const auto range0 = session.get_range({0, 64});
    if (range0.status != MediaHttpStatus::Partial206 ||
        range0.offset != 0 || range0.total_size != 4096 ||
        range0.bytes.size() != 64) return 22;
    const auto range_mid = session.get_range({1000, 128});
    if (range_mid.status != MediaHttpStatus::Partial206 ||
        range_mid.offset != 1000 || range_mid.bytes.size() != 128) return 23;
    const auto range416 = session.get_range({4096, 16});
    if (range416.status != MediaHttpStatus::RangeNotSatisfiable416 ||
        range416.total_size != 4096) return 24;
    const auto expired = session.get_range({0, 32});
    if (expired.status != MediaHttpStatus::SessionExpired ||
        session.expired_session_count() != 1) return 25;

    if (!client.heartbeat().ok()) return 26;
    if (!client.unsubscribe().ok()) return 27;
    if (!client.session().empty()) return 28;
    std::cout << "{\"registered\":true,\"denied_without_rpc\":" << denied
              << ",\"announce_accepted\":1,\"retracted\":1,"
              << "\"partial_share_evicted\":1,"
              << "\"http_head\":1,\"http_206\":2,\"http_416\":1,"
              << "\"session_expired\":1,\"session_cleared\":true}\n";
    return 0;
}
"""


def canonical_json(obj: dict) -> str:
    return json.dumps(obj, sort_keys=True, separators=(",", ":"), ensure_ascii=False)


def verify_signature(pubkey_hex: str, params: dict, sig_hex: str,
                     method: str, secret_field: str,
                     tmp_dir: Path, tag: str) -> bool:
    if not re.fullmatch(r"[0-9a-f]{88}", pubkey_hex or ""):
        if os.environ.get("MED008_DEBUG") == "1":
            print("MED008_DEBUG bad pubkey:", repr(pubkey_hex))
        return False
    if not re.fullmatch(r"[0-9a-f]{128}", sig_hex or ""):
        if os.environ.get("MED008_DEBUG") == "1":
            print("MED008_DEBUG bad sig:", repr(sig_hex))
        return False
    unsigned = dict(params)
    unsigned.pop(secret_field, None)
    payload = (method + "\n" + params.get("nonce", "") + "\n" +
               hashlib.sha256(canonical_json(unsigned).encode("utf-8")).hexdigest())
    der = tmp_dir / f"{tag}.der"
    pem = tmp_dir / f"{tag}.pem"
    msg = tmp_dir / f"{tag}.bin"
    sig = tmp_dir / f"{tag}.sig"
    der.write_bytes(bytes.fromhex(pubkey_hex))
    msg.write_bytes(payload.encode("utf-8"))
    sig.write_bytes(bytes.fromhex(sig_hex))
    conv = subprocess.run(["openssl", "pkey", "-pubin", "-inform", "DER",
                           "-in", str(der), "-out", str(pem)],
                          capture_output=True, check=False)
    if conv.returncode != 0:
        return False
    check = subprocess.run(["openssl", "pkeyutl", "-verify", "-pubin",
                            "-inkey", str(pem), "-rawin", "-in", str(msg),
                            "-sigfile", str(sig)],
                           capture_output=True, check=False)
    if check.returncode != 0 and os.environ.get("MED008_DEBUG") == "1":
        print("MED008_DEBUG verify failed:", method, repr(payload),
              canonical_json(unsigned), check.stderr.decode("utf-8", "replace"))
    return check.returncode == 0


class RendezvousMock(http.server.BaseHTTPRequestHandler):
    calls: list[dict] = []
    tmp_dir: Path = Path(".")
    failures: list[str] = []
    expected_pubkey: str = ""
    session_expired: bool = False
    http_events: list[dict] = []
    asset_payload = bytes((i * 31 + 7) % 256 for i in range(4096))

    def log_message(self, fmt, *args):
        return

    def do_HEAD(self):
        self.http_events.append({"method": "HEAD", "path": self.path})
        if not self.asset_session_ok():
            return
        self.send_response(200)
        self.send_header("Content-Length", str(len(self.asset_payload)))
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("ETag", '"media-etag-1"')
        self.end_headers()

    def do_GET(self):
        self.http_events.append({"method": "GET", "path": self.path,
                                 "range": self.headers.get("Range", "")})
        if not self.asset_session_ok():
            return
        size = len(self.asset_payload)
        range_hdr = self.headers.get("Range", "")
        if not range_hdr.startswith("bytes="):
            self.send_response(200)
            self.send_header("Content-Length", str(size))
            self.end_headers()
            self.wfile.write(self.asset_payload)
            return
        start_s, end_s = range_hdr[len("bytes="):].split("-", 1)
        start = int(start_s)
        if start >= size:
            # Expire session only after the 416 probe so subsequent reads
            # verify session-expiry handling.
            type(self).session_expired = True
            self.send_response(416)
            self.send_header("Content-Range", f"bytes */{size}")
            self.end_headers()
            return
        end = min(int(end_s), size - 1)
        chunk = self.asset_payload[start:end + 1]
        self.send_response(206)
        self.send_header("Content-Range", f"bytes {start}-{end}/{size}")
        self.send_header("Content-Length", str(len(chunk)))
        self.end_headers()
        self.wfile.write(chunk)

    def asset_session_ok(self) -> bool:
        if type(self).session_expired or \
                self.headers.get("X-Falcon-Session") != "media-session-1":
            self.send_response(401)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return False
        return True

    def do_POST(self):
        length = int(self.headers.get("Content-Length", "0"))
        body = self.rfile.read(length)
        try:
            request = json.loads(body.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            self.fail("bad JSON request")
            return
        method = request.get("method", "")
        params = request.get("params", {})
        self.calls.append({"method": method, "params": params})
        result = {}
        if method == "falcon.swarm.register":
            if not type(self).expected_pubkey:
                type(self).expected_pubkey = params.get("pubkey", "")
            if "challenge_sig" in params:
                if not verify_signature(params.get("pubkey", ""), params,
                                        params["challenge_sig"], method,
                                        "challenge_sig", self.tmp_dir, "reg"):
                    self.fail("register step2 Ed25519 signature rejected")
                    return
                result = {"session": "s-standalone", "heartbeat_interval_s": 30}
            else:
                result = {"challenge": "challenge-mock"}
        elif method in ("falcon.swarm.announce", "falcon.swarm.retract"):
            pubkey = type(self).expected_pubkey
            if not verify_signature(pubkey, params, params.get("sig", ""),
                                    method, "sig", self.tmp_dir,
                                    method.rsplit(".", 1)[-1]):
                self.fail(f"{method} Ed25519 signature rejected")
                return
            result = ({"accepted": 1, "rejected": 0} if "announce" in method
                      else {"removed": 1, "unknown": 0})
        elif method == "falcon.swarm.query":
            result = {"sha256": params.get("sha256"), "sources": []}
        elif method in ("falcon.swarm.heartbeat", "falcon.swarm.unsubscribe"):
            result = {}
        else:
            self.fail(f"unexpected method {method}")
            return
        if params.get("session") not in (None, "s-standalone") and \
                method != "falcon.swarm.register":
            self.fail("unexpected session")
            return
        response = json.dumps({"jsonrpc": "2.0", "id": request.get("id"),
                               "result": result}).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)

    def fail(self, message: str):
        self.failures.append(message)
        response = json.dumps({"jsonrpc": "2.0", "id": 0,
                               "error": {"code": -32005,
                                         "message": message}}).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(response)))
        self.end_headers()
        self.wfile.write(response)


def check_repo(repo: Path) -> list[str]:
    errors: list[str] = []
    texts = {}
    for rel in SWARM_FILES:
        path = repo / rel
        if not path.is_file():
            errors.append(f"missing media swarm client file: {rel}")
            continue
        text = path.read_text(encoding="utf-8")
        texts[rel] = text
        for token in FORBIDDEN_TOKENS:
            if token in text:
                errors.append(f"{rel} leaks forbidden dependency token '{token}'")
    media_cmake = (repo / "libs/media/CMakeLists.txt").read_text(encoding="utf-8")
    for token in ("falcon_ws_protocol", "falcon_daemon_core", "Falcon::core",
                  "Qt6", "apps/swarmd", "apps/daemon"):
        if token in media_cmake:
            errors.append(f"libs/media/CMakeLists.txt leaks '{token}'")
    if "add_library(falcon_media_swarm_client" not in media_cmake:
        errors.append("falcon_media_swarm_client target missing")
    if "LABELS MED-008" not in media_cmake:
        errors.append("MED-008 GTest target missing")
    if "LABELS MED-009" not in media_cmake:
        errors.append("MED-009 GTest target missing")
    if "src/http_range_session.cpp" not in media_cmake:
        errors.append("MED-012 HTTP range session source missing")

    wire_header = (repo / "apps/swarmd/src/common/swarm_protocol.hpp").read_text(
        encoding="utf-8")
    client_header = texts.get(SWARM_FILES[0], "")
    for method in WIRE_METHODS:
        if method not in wire_header:
            errors.append(f"wire method missing from swarmd protocol: {method}")
        if method not in client_header:
            errors.append(f"wire method missing from media client: {method}")
    return errors


def self_test() -> int:
    allow = {"libs/media/src/media_swarm_client.cpp":
             "#include <falcon/media/swarm_source.hpp>\n"
             "#include <nlohmann/json.hpp>\n"}
    assert not [t for t in FORBIDDEN_TOKENS if t in allow[
        "libs/media/src/media_swarm_client.cpp"]], "allow fixture must pass"
    forbids = [
        "#include <falcon/daemon/daemon.hpp>",
        "#include <falcon_ws_protocol/frame.hpp>",
        "target_link_libraries(... falcon_daemon_core)",
        "#include <QObject>",
        "apps/swarmd/src/client/swarm_client.hpp",
    ]
    for i, text in enumerate(forbids):
        assert any(tok in text for tok in FORBIDDEN_TOKENS), \
            f"forbid fixture {i} must fail"
    assert canonical_json({"b": 1, "a": 2}) == '{"a":2,"b":1}'
    print(f"MED-008 swarm client self-test: allow 1/1, forbid {len(forbids)}/{len(forbids)}")
    return 0


def runtime(repo: Path, install_prefix: Path, build_dir: Path,
            extra_cmake: list[str]) -> int:
    install_prefix = install_prefix.resolve()
    if not (install_prefix / "lib/cmake/Falcon/FalconConfig.cmake").is_file():
        print(f"MED-008 runtime FAILED: missing FalconConfig.cmake in {install_prefix}")
        return 1
    build_dir = build_dir.resolve()
    if build_dir.exists():
        shutil.rmtree(build_dir, ignore_errors=True)
    src_dir = build_dir / "consumer"
    src_dir.mkdir(parents=True, exist_ok=True)
    (src_dir / "CMakeLists.txt").write_text(CONSUMER_CMAKE, encoding="utf-8")
    (src_dir / "main.cpp").write_text(CONSUMER_CPP, encoding="utf-8")

    configure = ["cmake", "-S", str(src_dir), "-B", str(build_dir),
                 "-G", "Ninja", "-DCMAKE_BUILD_TYPE=Release",
                 f"-DCMAKE_PREFIX_PATH={install_prefix.as_posix()}"]
    configure.extend(extra_cmake)
    out = subprocess.run(configure, capture_output=True, text=True, errors="replace", check=False)
    if out.returncode != 0:
        print("MED-008 consumer configure FAILED:\n" + out.stdout[-3000:] +
              out.stderr[-3000:])
        return 1
    built = subprocess.run(["cmake", "--build", str(build_dir)],
                           capture_output=True, text=True, errors="replace", check=False)
    if built.returncode != 0:
        print("MED-008 consumer build FAILED:\n" + built.stdout[-3000:] +
              built.stderr[-3000:])
        return 1

    ninja_text = (build_dir / "build.ninja").read_text(encoding="utf-8",
                                                       errors="replace")
    link_lines = [line for line in ninja_text.splitlines()
                  if "media_swarm_standalone" in line and
                  ("LINK_LIBRARIES" in line or " -o " in line or ".lib" in line)]
    link_blob = "\n".join(link_lines)
    leaked = [tok for tok in LINK_FORBIDDEN if tok in link_blob]
    if leaked:
        print(f"MED-008 consumer link closure FAILED: {leaked}")
        return 1

    exe_candidates = [build_dir / "media_swarm_standalone.exe",
                      build_dir / "media_swarm_standalone"]
    exe = next((p for p in exe_candidates if p.is_file()), None)
    if exe is None:
        print("MED-008 runtime FAILED: standalone executable not found")
        return 1

    tmp_dir = Path(tempfile.mkdtemp(prefix="med008-"))
    RendezvousMock.calls = []
    RendezvousMock.failures = []
    RendezvousMock.tmp_dir = tmp_dir
    RendezvousMock.expected_pubkey = ""
    RendezvousMock.session_expired = False
    RendezvousMock.http_events = []
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), RendezvousMock)
    port = server.server_address[1]
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    try:
        run = subprocess.run([str(exe), f"http://127.0.0.1:{port}"],
                             capture_output=True, text=True, errors="replace", timeout=30,
                             check=False)
        summary = None
        for line in run.stdout.splitlines():
            if line.startswith("{"):
                summary = json.loads(line)
        expected_methods = [
            "falcon.swarm.register", "falcon.swarm.register",
            "falcon.swarm.query", "falcon.swarm.announce",
            "falcon.swarm.retract", "falcon.swarm.announce",
            "falcon.swarm.retract", "falcon.swarm.heartbeat",
            "falcon.swarm.unsubscribe",
        ]
        observed_methods = [c["method"] for c in RendezvousMock.calls]
        assert run.returncode == 0, (
            f"consumer exited {run.returncode}: {run.stdout} {run.stderr} "
            f"calls={observed_methods} failures={RendezvousMock.failures} "
            f"http_events={RendezvousMock.http_events}")
        assert summary == {"registered": True, "denied_without_rpc": 4,
                           "announce_accepted": 1, "retracted": 1,
                           "partial_share_evicted": 1,
                           "http_head": 1, "http_206": 2, "http_416": 1,
                           "session_expired": 1,
                           "session_cleared": True}, summary
        assert [e["method"] for e in RendezvousMock.http_events] == [
            "HEAD", "GET", "GET", "GET", "GET"], RendezvousMock.http_events
        assert observed_methods == expected_methods, observed_methods
        assert RendezvousMock.failures == [], RendezvousMock.failures
        assert "s-standalone" in str(RendezvousMock.calls)
        first_pubkey = RendezvousMock.calls[0]["params"]["pubkey"]
        assert all(c["params"].get("pubkey", first_pubkey) == first_pubkey
                   for c in RendezvousMock.calls)
    finally:
        server.shutdown()
        server.server_close()
    print("MED-008/009/012 standalone host runtime: clean "
          "(9 RPC calls, 4 gated without RPC, partial-share eviction retracted, "
          "HEAD/Range/206/416/401 verified, Ed25519 verified, link closure clean)")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--check", action="store_true")
    parser.add_argument("--runtime", action="store_true")
    parser.add_argument("--repo", type=Path)
    parser.add_argument("--install-prefix", type=Path)
    parser.add_argument("--build-dir", type=Path)
    parser.add_argument("--cmake-arg", action="append", default=[])
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if not args.repo:
        parser.error("--repo required")
    repo = args.repo.resolve()
    if args.check:
        errors = check_repo(repo)
        if errors:
            print("MED-008 swarm client boundaries FAILED:")
            for err in errors:
                print(f"  - {err}")
            return 1
        print("MED-008 swarm client boundaries: clean")
        if not args.runtime:
            return 0
    if args.runtime:
        if not args.install_prefix or not args.build_dir:
            parser.error("--runtime requires --install-prefix and --build-dir")
        return runtime(repo, args.install_prefix, args.build_dir,
                       args.cmake_arg)
    parser.error("specify --self-test, --check or --runtime")
    return 2


if __name__ == "__main__":
    sys.exit(main())
