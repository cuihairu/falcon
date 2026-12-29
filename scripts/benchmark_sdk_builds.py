#!/usr/bin/env python3
"""SDK-023: package size, cold-start, memory and transfer benchmarks for SDK builds.

Measures each mobile-oriented protocol configuration (mob-lite, mob-extended)
using standalone public-header consumers linked only against Falcon::download:

  * package size: installed SDK static libraries + installed public headers +
    consumer executables;
  * cold start: elapsed wall time and peak working set of the capability probe;
  * transfer: local loopback HTTP transfer of a fixed 8 MiB payload, median
    throughput, elapsed time and peak working set, with SHA-256 verification.

Results are recorded in docs/performance/sdk-build-benchmarks.json. Honest
boundary: measurements come from the host Windows x86_64 toolchain as a
proxy; they are not mobile device or cross-compiled measurements.

Usage:
  python3 scripts/benchmark_sdk_builds.py --self-test
  python3 scripts/benchmark_sdk_builds.py --check-report <report.json>
  python3 scripts/benchmark_sdk_builds.py --repo <root> --prefix <cmake-prefix> \
      --work-dir <dir> --output <report.json>
"""
import argparse
import ctypes
import hashlib
import http.server
import json
import os
from pathlib import Path
import shutil
import statistics
import subprocess
import sys
import threading
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from verify_mobile_protocol_configs import (
    CONFIGS,
    PROBE_URLS,
    build_config,
    check_closure,
    check_report,
    run,
)

SCHEMA_VERSION = 1
PAYLOAD_SIZE = 8 * 1024 * 1024
COLD_START_RUNS = 7
TRANSFER_RUNS = 3


class BenchmarkHandler(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_args):
        pass


def median(values: list[float]) -> float:
    return statistics.median(values) if values else 0.0


def p95(values: list[float]) -> float:
    if not values:
        return 0.0
    ordered = sorted(values)
    index = min(len(ordered) - 1, int(round(0.95 * (len(ordered) - 1))))
    return ordered[index]


class PROCESS_MEMORY_COUNTERS_EX(ctypes.Structure):
    _fields_ = [
        ("cb", ctypes.c_uint32),
        ("PageFaultCount", ctypes.c_uint32),
        ("PeakWorkingSetSize", ctypes.c_size_t),
        ("WorkingSetSize", ctypes.c_size_t),
        ("QuotaPeakPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPagedPoolUsage", ctypes.c_size_t),
        ("QuotaPeakNonPagedPoolUsage", ctypes.c_size_t),
        ("QuotaNonPagedPoolUsage", ctypes.c_size_t),
        ("PagefileUsage", ctypes.c_size_t),
        ("PeakPagefileUsage", ctypes.c_size_t),
        ("PrivateUsage", ctypes.c_size_t),
    ]


def open_process_handle(pid: int):
    if sys.platform != "win32":
        return None
    kernel32 = ctypes.windll.kernel32
    kernel32.OpenProcess.argtypes = [ctypes.c_uint32, ctypes.c_int, ctypes.c_uint32]
    kernel32.OpenProcess.restype = ctypes.c_void_p
    return kernel32.OpenProcess(0x1000 | 0x0010, 0, pid)  # QUERY_INFORMATION | VM_READ


def peak_rss_kb_from_handle(handle) -> int:
    if not handle:
        return 0
    if sys.platform == "win32":
        counters = PROCESS_MEMORY_COUNTERS_EX()
        counters.cb = ctypes.sizeof(counters)
        ok = ctypes.windll.psapi.GetProcessMemoryInfo(
            ctypes.c_void_p(handle), ctypes.byref(counters), counters.cb)
        return int(counters.PeakWorkingSetSize // 1024) if ok else 0
    return 0


def close_process_handle(handle) -> None:
    if handle and sys.platform == "win32":
        ctypes.windll.kernel32.CloseHandle(ctypes.c_void_p(handle))


def run_measured(cmd: list[str], extra_path: list[Path]) -> tuple[float, int]:
    env = os.environ.copy()
    if extra_path:
        env["PATH"] = os.pathsep.join(str(p) for p in extra_path
                                      if p.is_dir()) + os.pathsep + env.get("PATH", "")
    start = time.perf_counter()
    proc = subprocess.Popen([str(c) for c in cmd], env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)
    handle = open_process_handle(proc.pid)
    stdout, _ = proc.communicate(timeout=180)
    elapsed_ms = (time.perf_counter() - start) * 1000.0
    peak_kb = peak_rss_kb_from_handle(handle)
    close_process_handle(handle)
    if proc.returncode != 0:
        raise RuntimeError(f"command failed ({proc.returncode}): {cmd}\n{stdout}")
    return elapsed_ms, peak_kb


def package_sizes(install: Path, extra_libs: list[str], executables: list[Path]) -> dict:
    sizes: dict[str, int] = {}
    for lib in ("falcon_download.lib", "falcon_protocols.lib", "falcon_core.lib",
                "falcon_scheduler.lib", *extra_libs):
        path = install / "lib" / lib
        if path.is_file():
            sizes[lib] = path.stat().st_size
    headers = sorted((install / "include" / "falcon").glob("*.hpp"))
    sizes["public_headers_total"] = sum(p.stat().st_size for p in headers)
    sizes["public_header_count"] = len(headers)
    for exe in executables:
        if exe.is_file():
            sizes[exe.name] = exe.stat().st_size
    return sizes


def measure_cold_start(exe: Path, work: Path, expected: list[str],
                       extra_path: list[Path]) -> dict:
    report = work / "cold-start.json"
    elapsed: list[float] = []
    peak: list[int] = []
    for _ in range(COLD_START_RUNS):
        ms, rss = run_measured(
            [exe, ",".join(expected), ",".join(PROBE_URLS), report], extra_path)
        elapsed.append(ms)
        peak.append(rss)
    return {
        "runs": COLD_START_RUNS,
        "elapsed_ms_median": round(median(elapsed), 3),
        "elapsed_ms_p95": round(p95(elapsed), 3),
        "peak_working_set_kb_median": int(median(peak)),
        "peak_working_set_kb_max": max(peak),
    }


def measure_transfer(exe: Path, work: Path, url: str, digest: str,
                     extra_path: list[Path]) -> dict:
    out = work / "transfer-out"
    shutil.rmtree(out, ignore_errors=True)
    out.mkdir(parents=True, exist_ok=True)
    report = work / "transfer.json"
    elapsed: list[float] = []
    throughput: list[float] = []
    peak: list[int] = []
    for _ in range(TRANSFER_RUNS):
        (out / "bench.bin").unlink(missing_ok=True)
        run_measured([exe, url, out, "bench.bin", digest, report], extra_path)
        data = json.loads(report.read_text(encoding="utf-8"))
        if data.get("status") != "Completed" or data.get("bytes") != PAYLOAD_SIZE:
            raise RuntimeError(f"benchmark transfer invalid: {data}")
        elapsed.append(data["elapsed_ms"])
        throughput.append(data["throughput_mbps"])
        # Peak RSS is collected by run_measured; repeat a single measured run
        # for a stable peak reading without perturbing transfer timing.
        _, rss = run_measured([exe, url, out, "bench.bin", digest, report], extra_path)
        peak.append(rss)
    actual = hashlib.sha256((out / "bench.bin").read_bytes()).hexdigest()
    if actual != digest:
        raise RuntimeError("benchmark transfer SHA-256 mismatch")
    return {
        "runs": TRANSFER_RUNS,
        "payload_bytes": PAYLOAD_SIZE,
        "sha256": digest,
        "elapsed_ms_median": round(median(elapsed), 3),
        "throughput_mbps_median": round(median(throughput), 3),
        "peak_working_set_kb_median": int(median(peak)),
    }


def check_benchmark_report(report: dict) -> list[str]:
    errors = check_report({"schema_version": SCHEMA_VERSION,
                           "configs": report.get("configs", {})})
    for name in CONFIGS:
        entry = report.get("configs", {}).get(name, {})
        bench = entry.get("benchmarks", {})
        cold = bench.get("cold_start", {})
        transfer = bench.get("transfer", {})
        if cold.get("runs", 0) <= 0 or cold.get("elapsed_ms_median", 0) <= 0:
            errors.append(f"{name}: missing cold-start measurements")
        if cold.get("peak_working_set_kb_median", 0) <= 0:
            errors.append(f"{name}: missing cold-start memory measurement")
        if transfer.get("payload_bytes") != PAYLOAD_SIZE:
            errors.append(f"{name}: unexpected transfer payload size")
        if transfer.get("throughput_mbps_median", 0) <= 0:
            errors.append(f"{name}: missing transfer throughput")
        if transfer.get("peak_working_set_kb_median", 0) <= 0:
            errors.append(f"{name}: missing transfer memory measurement")
        sizes = bench.get("package_sizes", {})
        if sizes.get("public_header_count", 0) <= 0:
            errors.append(f"{name}: missing installed header count")
    return errors


def self_test() -> int:
    assert median([]) == 0.0
    assert median([10.0, 20.0, 30.0]) == 20.0
    assert p95([1.0, 2.0, 3.0, 4.0]) == 4.0
    handle = open_process_handle(os.getpid())
    assert peak_rss_kb_from_handle(handle) >= 0
    close_process_handle(handle)
    sample = {"schema_version": SCHEMA_VERSION, "configs": {}}
    for name, protocols in (("mob-lite", ["http"]),
                            ("mob-extended", ["ftp", "http", "metalink", "webdav"])):
        checks = []
        for url in PROBE_URLS:
            scheme = url.split("://", 1)[0]
            protocol = {"https": "http", "ftps": "ftp", "davs": "webdav",
                        "meta4": "metalink"}.get(scheme, scheme)
            supported = protocol in protocols
            checks.append({"url": url, "protocol": protocol, "supported": supported,
                           "error": "" if supported else "Unsupported protocol: No handler for URL"})
        sample["configs"][name] = {
            "expected_protocols": protocols, "protocols": protocols,
            "link_closure": ["Falcon::download"], "trimming_check": "clean",
            "url_checks": checks,
            "artifact_sizes": {"falcon_protocols.lib": 100 if name == "mob-lite" else 200},
            "benchmarks": {
                "package_sizes": {"public_header_count": 36,
                                  "falcon_protocols.lib": 100 if name == "mob-lite" else 200},
                "cold_start": {"runs": COLD_START_RUNS, "elapsed_ms_median": 12.0,
                               "peak_working_set_kb_median": 1024},
                "transfer": {"runs": TRANSFER_RUNS, "payload_bytes": PAYLOAD_SIZE,
                             "throughput_mbps_median": 50.0,
                             "peak_working_set_kb_median": 2048},
            },
        }
    assert not check_benchmark_report(sample), check_benchmark_report(sample)
    bad = json.loads(json.dumps(sample))
    bad["configs"]["mob-lite"]["benchmarks"]["transfer"]["payload_bytes"] = 1
    assert check_benchmark_report(bad), "failed to reject wrong payload size"
    bad = json.loads(json.dumps(sample))
    bad["configs"]["mob-extended"]["benchmarks"]["cold_start"]["peak_working_set_kb_median"] = 0
    assert check_benchmark_report(bad), "failed to reject missing memory measurement"
    print("SDK-023 self-test: allow 2/2, forbid 2/2")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--self-test", action="store_true")
    parser.add_argument("--check-report")
    parser.add_argument("--repo")
    parser.add_argument("--prefix")
    parser.add_argument("--work-dir")
    parser.add_argument("--output")
    args = parser.parse_args()
    if args.self_test:
        return self_test()
    if args.check_report:
        errors = check_benchmark_report(
            json.loads(Path(args.check_report).read_text(encoding="utf-8")))
        for err in errors:
            print(err)
        print(f"SDK-023 report: {'clean' if not errors else 'FAILED'}")
        return 1 if errors else 0
    if not all((args.repo, args.prefix, args.work_dir, args.output)):
        parser.error("--repo, --prefix, --work-dir and --output are required")
    repo = Path(args.repo).resolve()
    prefix = Path(args.prefix).resolve()
    work = Path(args.work_dir).resolve()
    work.mkdir(parents=True, exist_ok=True)

    fixture_dir = work / "fixture"
    fixture_dir.mkdir(exist_ok=True)
    payload = bytes((i * 17 + 3) % 251 for i in range(PAYLOAD_SIZE))
    fixture = fixture_dir / "bench.bin"
    fixture.write_bytes(payload)
    digest = hashlib.sha256(payload).hexdigest()
    server = http.server.ThreadingHTTPServer(
        ("127.0.0.1", 0),
        lambda *a, **kw: BenchmarkHandler(*a, directory=str(fixture_dir), **kw))
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    url = f"http://127.0.0.1:{server.server_address[1]}/bench.bin"
    try:
        configs = {}
        for name in CONFIGS:
            entry = build_config(repo, prefix, work, name)
            install = work / name / "install"
            probe_exe = work / name / "consumer-build" / (
                "sdk_mobile_capabilities.exe" if sys.platform == "win32"
                else "sdk_mobile_capabilities")
            bench_build = work / name / "bench-build"
            run(["cmake", "-S", repo / "examples" / "sdk_transfer_bench",
                 "-B", bench_build, "-G", "Ninja",
                 f"-DCMAKE_PREFIX_PATH={install};{prefix}",
                 "-DCMAKE_BUILD_TYPE=Release"])
            run(["cmake", "--build", bench_build])
            bench_exe = bench_build / ("sdk_transfer_bench.exe" if sys.platform == "win32"
                                       else "sdk_transfer_bench")
            bench_closure = [line.strip() for line in
                             (bench_build / "sdk_link_closure.txt").read_text(
                                 encoding="utf-8").splitlines() if line.strip()]
            if check_closure(bench_closure):
                raise RuntimeError(f"{name}: transfer benchmark closure is not clean")
            extra_path = [prefix / "bin", install / "bin"]
            extra_libs = ["falcon_plugin_ftp.lib", "falcon_plugin_webdav.lib",
                          "libmetalink.lib"] if name == "mob-extended" else []
            cold_dir = work / name / "cold"
            transfer_dir = work / name / "transfer"
            cold_dir.mkdir(parents=True, exist_ok=True)
            transfer_dir.mkdir(parents=True, exist_ok=True)
            entry["benchmarks"] = {
                "package_sizes": package_sizes(install, extra_libs,
                                               [probe_exe, bench_exe]),
                "cold_start": measure_cold_start(probe_exe, cold_dir,
                                                 entry["expected_protocols"], extra_path),
                "transfer": measure_transfer(bench_exe, transfer_dir,
                                             url, digest, extra_path),
            }
            configs[name] = entry
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
    report = {"schema_version": SCHEMA_VERSION, "configs": configs}
    errors = check_benchmark_report(report)
    if errors:
        for err in errors:
            print(err)
        return 1
    out = Path(args.output).resolve()
    out.parent.mkdir(parents=True, exist_ok=True)
    out.write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
    print(f"SDK-023 benchmark report written: {out}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
