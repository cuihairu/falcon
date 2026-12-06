#!/usr/bin/env python3
"""APPIMG-PLUGINS-001: clean-system acceptance harness for the packaged
Falcon drives runtime plugins.

The AppImage bundles three drives runtime plugins (cloud_storage /
resource_search / config_storage) under `<exe dir>/falcon/plugins`. This
harness mirrors the production PluginLoader discovery contract (dlopen ->
falcon_plugin_entry -> ABI check -> falcon_plugin_set_host -> descriptor
switch), then exercises the four acceptance criteria offline through the
stable C ABI with a stubbed host (malloc/free allocator + canned HTTP), so
it runs on a clean box with no network and no Falcon exe:

  1. discovery      -- all three services resolve from the plugin dir
  2. search         -- resource_search loads a config, is_available() and
                       search_one() return hits through stub HTTP
  3. config         -- config_storage saves a credential, the handle is
                       destroyed and re-created (simulating a restart),
                       and the credential reads back intact
  4. cloud flow     -- cloud_storage can_handle() + extract_share_link()
                       parse a canned Lanzou share page

Usage:
    accept_appimage_plugins.py [--plugins DIR] [--json]

DIR defaults to looking next to the extracted AppImage payload. The harness
fails loudly (non-zero exit) if any plugin is missing or misbehaves, so it
doubles as the in-payload smoke the nightly AppImage job already runs, but
with the full acceptance surface.
"""
from __future__ import annotations

import argparse
import ctypes
import json
import os
import sys
import tempfile
from ctypes import (
    CDLL,
    POINTER,
    byref,
    c_char_p,
    c_int,
    c_int32,
    c_size_t,
    c_uint32,
    c_void_p,
)

# ---- ABI constants (mirror libs/core/include/falcon/abi/drive_api.h) --------
FALCON_PLUGIN_ABI_MAJOR = 1
FALCON_PLUGIN_ABI_MINOR = 0
FALCON_PLUGIN_ABI_VERSION = (FALCON_PLUGIN_ABI_MAJOR << 16) | FALCON_PLUGIN_ABI_MINOR

FALCON_SERVICE_CLOUD_STORAGE = 1
FALCON_SERVICE_RESOURCE_SEARCH = 2
FALCON_SERVICE_CONFIG_STORAGE = 3

KIND_NAMES = {
    FALCON_SERVICE_CLOUD_STORAGE: "cloud_storage",
    FALCON_SERVICE_RESOURCE_SEARCH: "resource_search",
    FALCON_SERVICE_CONFIG_STORAGE: "config_storage",
}

ENTRY_SYMBOL = b"falcon_plugin_entry"
SET_HOST_SYMBOL = b"falcon_plugin_set_host"

PLUGIN_SUFFIXES = (".so", ".dylib", ".dll")
PLUGIN_PREFIX = "libfalcon_drive_"


# ---- ctypes structure definitions (field order matches the header) ----------


class falcon_str(ctypes.Structure):
    _fields_ = [("data", c_char_p), ("size", c_uint32)]


class falcon_kv(ctypes.Structure):
    _fields_ = [("key", falcon_str), ("value", falcon_str)]


class falcon_http_header(ctypes.Structure):
    _fields_ = [("name", falcon_str), ("value", falcon_str)]


class falcon_http_response(ctypes.Structure):
    _fields_ = [
        ("body", falcon_str),
        ("status_code", c_int32),
        ("error", falcon_str),
    ]


class falcon_host_api(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("host_data", c_void_p),
        ("allocate", ctypes.CFUNCTYPE(c_void_p, c_void_p, c_size_t)),
        ("deallocate", ctypes.CFUNCTYPE(None, c_void_p, c_void_p)),
        ("http_get", ctypes.CFUNCTYPE(
            None, c_void_p, falcon_str,
            POINTER(falcon_http_header), c_uint32, c_int32,
            POINTER(falcon_http_response))),
        ("http_post", ctypes.CFUNCTYPE(
            None, c_void_p, falcon_str, falcon_str,
            POINTER(falcon_http_header), c_uint32, c_int32,
            POINTER(falcon_http_response))),
        ("log", ctypes.CFUNCTYPE(
            None, c_void_p, c_int, falcon_str)),
        ("extension", ctypes.CFUNCTYPE(c_void_p, c_void_p, falcon_str)),
    ]


class falcon_kv_array(ctypes.Structure):
    _fields_ = [("items", POINTER(falcon_kv)), ("count", c_uint32)]


class falcon_cloud_file(ctypes.Structure):
    _fields_ = [
        ("id", falcon_str),
        ("name", falcon_str),
        ("size", ctypes.c_uint64),
        ("type", falcon_str),
        ("md5", falcon_str),
        ("modified_time", falcon_str),
        ("download_url", falcon_str),
        ("share_url", falcon_str),
        ("password", falcon_str),
    ]


class falcon_extraction_result(ctypes.Structure):
    _fields_ = [
        ("success", ctypes.c_bool),
        ("recognized", ctypes.c_bool),
        ("error_message", falcon_str),
        ("platform_name", falcon_str),
        ("platform_type", c_uint32),
        ("files", POINTER(falcon_cloud_file)),
        ("file_count", c_uint32),
    ]


# self is declared c_void_p (an opaque handle); callers pass byref(plugin)
# which converts to c_void_p, and the plugin casts back to its own type
# internally. This also sidesteps the ctypes forward-reference problem for a
# structure whose method pointers take a pointer to itself.
class falcon_drive_plugin(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("plugin_data", c_void_p),
        ("destroy", ctypes.CFUNCTYPE(None, c_void_p)),
        ("platform_name", ctypes.CFUNCTYPE(falcon_str, c_void_p)),
        ("platform_type", ctypes.CFUNCTYPE(c_uint32, c_void_p)),
        ("can_handle", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str)),
        ("extract_share_link", ctypes.CFUNCTYPE(
            None, c_void_p, falcon_str, falcon_str,
            POINTER(falcon_extraction_result))),
        ("free_result", ctypes.CFUNCTYPE(
            None, c_void_p, POINTER(falcon_extraction_result))),
        ("get_download_url", ctypes.CFUNCTYPE(
            falcon_str, c_void_p, falcon_str, c_void_p)),
        ("authenticate", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str)),
        ("get_user_info", ctypes.CFUNCTYPE(
            c_uint32, c_void_p, POINTER(falcon_kv), c_uint32)),
        ("get_quota_info", ctypes.CFUNCTYPE(
            c_uint32, c_void_p, POINTER(falcon_kv), c_uint32)),
        ("extension", ctypes.CFUNCTYPE(
            c_void_p, c_void_p, falcon_str)),
    ]


class falcon_cloud_service(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("plugin_count", ctypes.CFUNCTYPE(c_uint32, c_void_p)),
        ("create_plugin", ctypes.CFUNCTYPE(
            c_void_p, c_void_p, c_uint32, POINTER(falcon_host_api))),
        ("service_data", c_void_p),
    ]


class falcon_search_result(ctypes.Structure):
    _fields_ = [
        ("title", falcon_str),
        ("url", falcon_str),
        ("source", falcon_str),
        ("size", ctypes.c_uint64),
        ("type", falcon_str),
        ("seeds", c_int32),
        ("peers", c_int32),
        ("confidence", ctypes.c_double),
        ("hash", falcon_str),
        ("publish_date", falcon_str),
        ("metadata", falcon_kv_array),
    ]


class falcon_search_results(ctypes.Structure):
    _fields_ = [
        ("items", POINTER(falcon_search_result)),
        ("count", c_uint32),
    ]


class falcon_search_query(ctypes.Structure):
    _fields_ = [
        ("keyword", falcon_str),
        ("category", falcon_str),
        ("min_size", ctypes.c_uint64),
        ("max_size", ctypes.c_uint64),
        ("min_seeds", c_int32),
        ("limit", ctypes.c_uint64),
        ("page", c_int32),
        ("sort_by", falcon_str),
        ("sort_desc", ctypes.c_bool),
    ]


class falcon_search_engine_config(ctypes.Structure):
    _fields_ = [
        ("name", falcon_str),
        ("base_url", falcon_str),
        ("search_path", falcon_str),
        ("headers", POINTER(falcon_kv)),
        ("header_count", c_uint32),
        ("params", POINTER(falcon_kv)),
        ("param_count", c_uint32),
        ("encoding", falcon_str),
        ("delay_ms", c_int32),
        ("enabled", ctypes.c_bool),
        ("weight", ctypes.c_double),
        ("response_format", falcon_str),
        ("selectors", POINTER(falcon_kv)),
        ("selector_count", c_uint32),
        ("path_pattern", falcon_str),
    ]


class falcon_search_engines(ctypes.Structure):
    _fields_ = [
        ("items", POINTER(falcon_search_engine_config)),
        ("count", c_uint32),
    ]


class falcon_cloud_config(ctypes.Structure):
    _fields_ = [
        ("name", falcon_str),
        ("provider", falcon_str),
        ("access_key", falcon_str),
        ("secret_key", falcon_str),
        ("region", falcon_str),
        ("bucket", falcon_str),
        ("endpoint", falcon_str),
        ("custom_domain", falcon_str),
        ("extra", falcon_kv_array),
        ("created_at", ctypes.c_int64),
        ("updated_at", ctypes.c_int64),
    ]


class falcon_cloud_configs(ctypes.Structure):
    _fields_ = [
        ("items", POINTER(falcon_cloud_config)),
        ("count", c_uint32),
    ]


class falcon_config_service(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("service_data", c_void_p),
        ("create", ctypes.CFUNCTYPE(c_void_p, c_void_p)),
        ("destroy", ctypes.CFUNCTYPE(None, c_void_p, c_void_p)),
        ("initialize", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str, falcon_str)),
        ("set_master_password", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str)),
        ("verify_master_password", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str)),
        ("save_cloud_config", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, POINTER(falcon_cloud_config))),
        ("get_cloud_config", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str, POINTER(falcon_cloud_config))),
        ("delete_cloud_config", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str)),
        ("list_cloud_configs", ctypes.CFUNCTYPE(
            c_uint32, c_void_p, POINTER(falcon_str), c_uint32)),
        ("free_configs", ctypes.CFUNCTYPE(None, c_void_p, POINTER(falcon_cloud_configs))),
        ("search_configs", ctypes.CFUNCTYPE(
            c_uint32, c_void_p, falcon_str, POINTER(falcon_cloud_configs))),
        ("update_cloud_config", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str, POINTER(falcon_cloud_config))),
        ("export_configs", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str, falcon_str)),
        ("import_configs", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str, falcon_str)),
        ("set_injection", ctypes.CFUNCTYPE(None, c_void_p, c_uint32, ctypes.c_bool)),
    ]


class falcon_search_service(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("service_data", c_void_p),
        ("load_config", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, falcon_str, POINTER(falcon_search_engines))),
        ("free_engines", ctypes.CFUNCTYPE(
            None, c_void_p, POINTER(falcon_search_engines))),
        ("search_one", ctypes.CFUNCTYPE(
            None, c_void_p, POINTER(falcon_search_engine_config),
            POINTER(falcon_search_query), POINTER(falcon_search_results))),
        ("free_results", ctypes.CFUNCTYPE(
            None, c_void_p, POINTER(falcon_search_results))),
        ("is_available", ctypes.CFUNCTYPE(
            ctypes.c_bool, c_void_p, POINTER(falcon_search_engine_config))),
    ]


class falcon_plugin_descriptor(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("kind", c_uint32),
        ("name", c_char_p),
        ("version", c_char_p),
        ("service", c_void_p),
    ]


class falcon_plugin_manifest(ctypes.Structure):
    _fields_ = [
        ("abi_version", c_uint32),
        ("name", c_char_p),
        ("version", c_char_p),
        ("descriptor_count", c_uint32),
        ("descriptors", POINTER(POINTER(falcon_plugin_descriptor))),
    ]


# ---- helpers ---------------------------------------------------------------


def cstr(value: str) -> falcon_str:
    """Build a falcon_str pointing at a NUL-terminated, refcounted buffer."""
    if not value:
        return falcon_str(None, 0)
    encoded = value.encode("utf-8")
    buf = ctypes.create_string_buffer(encoded, len(encoded) + 1)
    # Keep a reference alive on the struct via _owner; caller must keep the
    # returned object (and this buffer) alive for the duration of the call.
    s = falcon_str(ctypes.cast(buf, c_char_p), len(encoded))
    s._owner = buf  # type: ignore[attr-defined]
    return s


def read_str(value: falcon_str) -> str:
    if not value.data or value.size == 0:
        return ""
    return ctypes.string_at(value.data, value.size).decode("utf-8", "replace")


def abi_compatible(version: int) -> bool:
    return (version >> 16) == FALCON_PLUGIN_ABI_MAJOR


# ---- stub host -------------------------------------------------------------

# A canned Lanzou-style share page matching the plugin's exact regexes.
# The filename/size regexes are "filename":"..." and "size":"..." with NO
# space around the colon, so the marker text must carry that shape verbatim.
LANZOU_HTML = (
    "<html><head><title>share</title></head><body>"
    "<script>var share={\"filename\":\"报告.pdf\",\"size\":\"12.5M\"};"
    "</script>"
    "<div class=\"dinfo\">"
    "{'url': 'https://dl.example.com/abc123?k=xyz','pwd': ''}"
    "</div></body></html>"
)

# A canned JSON search response for the resource_search plugin's JSON engine.
# The parser accepts {"results":[...]}, a top-level array, or a single
# {title,url} object; title+url are both required per item.
SEARCH_JSON_BODY = json.dumps({
    "results": [
        {"title": "ubuntu-24.04.iso", "size": 5_500_000_000,
         "url": "https://mirror.example/ubuntu-24.04.iso", "seeders": 42},
        {"title": "debian-12.iso", "size": 700_000_000,
         "url": "https://mirror.example/debian-12.iso", "seeders": 7},
    ]
}).encode("utf-8")


class Host:
    """Stub falcon_host_api: malloc/free allocator + canned HTTP responses.

    The allocate/deallocate pair backs the plugin's StringArena. HTTP is
    served from a small URL-keyed table so the harness is fully offline.
    """

    def __init__(self):
        self.libc = CDLL("libc.so.6") if os.uname().sysname == "Linux" else CDLL("libc.dylib")
        self.libc.malloc.restype = c_void_p
        self.libc.malloc.argtypes = [c_size_t]
        self.libc.free.restype = None
        self.libc.free.argtypes = [c_void_p]

        # Field types on falcon_host_api are CFUNCTYPE descriptors, so each
        # bound method must be wrapped into the matching CFUNCTYPE instance.
        fields = falcon_host_api._fields_
        allocate_t = fields[2][1]
        deallocate_t = fields[3][1]
        http_get_t = fields[4][1]
        http_post_t = fields[5][1]
        log_t = fields[6][1]
        extension_t = fields[7][1]

        self.api = falcon_host_api()
        self.api.abi_version = FALCON_PLUGIN_ABI_VERSION
        self.api.host_data = None
        self.api.allocate = allocate_t(self._allocate)
        self.api.deallocate = deallocate_t(self._deallocate)
        self.api.http_get = http_get_t(self._http_get)
        self.api.http_post = http_post_t(self._http_post)
        self.api.log = log_t(self._log)
        self.api.extension = extension_t(self._extension)

    # -- allocator --
    def _allocate(self, host_data, nbytes):
        if nbytes == 0:
            nbytes = 1
        return self.libc.malloc(nbytes)

    def _deallocate(self, host_data, ptr):
        if ptr:
            self.libc.free(ptr)

    # -- canned HTTP --
    def _route(self, url: str):
        url = url or ""
        if "lanzou" in url or "/abc123" in url:
            return 200, LANZOU_HTML
        if "search" in url or "mirrors" in url:
            return 200, SEARCH_JSON_BODY
        return 404, b"not found"

    def _fill_response(self, out_ptr, status, body):
        resp = out_ptr.contents
        if body:
            if isinstance(body, str):
                body = body.encode("utf-8")
            buf = self.libc.malloc(len(body) + 1)
            ctypes.memmove(buf, body, len(body) + 1)
            resp.body = falcon_str(ctypes.cast(buf, c_char_p), len(body))
        else:
            resp.body = falcon_str(None, 0)
        resp.status_code = status
        resp.error = falcon_str(None, 0)

    def _http_get(self, host_data, url, headers, header_count, timeout, out):
        self._fill_response(out, *self._route(read_str(url)))

    def _http_post(self, host_data, url, body, headers, header_count, timeout, out):
        self._fill_response(out, *self._route(read_str(url)))

    def _log(self, host_data, level, message):
        # Silent by default; flip on for debugging discovery/parse failures.
        if os.environ.get("APPIMG_HARNESS_DEBUG"):
            sys.stderr.write("[plugin] " + read_str(message) + "\n")

    def _extension(self, host_data, ext_id):
        return None

    def set_host(self, lib):
        set_host = getattr(lib, SET_HOST_SYMBOL.decode(), None)
        if set_host is not None:
            set_host.restype = None
            set_host.argtypes = [POINTER(falcon_host_api)]
            set_host(byref(self.api))


# ---- discovery (mirrors PluginLoader::load_one) ----------------------------


class LoadedPlugin:
    def __init__(self, path, lib, manifest):
        self.path = path
        self.lib = lib
        self.manifest = manifest
        self.descriptors = []  # list of (kind, service_ptr)

    def close(self):
        # dlclose ordering is not load-bearing for the harness; the process
        # exit reclaims everything. Kept for symmetry with the loader.
        pass


def discover_plugins(plugin_dir, host):
    """Load every libfalcon_drive_*.so in plugin_dir, mirroring load_one.

    Returns (loaded, errors). loaded is a list of LoadedPlugin; only
    descriptors that pass the service-vtable contract are accepted.
    """
    loaded = []
    errors = []
    if not os.path.isdir(plugin_dir):
        return loaded, [f"{plugin_dir}: not a directory"]

    names = sorted(
        n for n in os.listdir(plugin_dir)
        if n.startswith(PLUGIN_PREFIX) and n.endswith(PLUGIN_SUFFIXES)
    )
    if not names:
        return loaded, [f"{plugin_dir}: no {PLUGIN_PREFIX}*.so plugins found"]

    for name in names:
        path = os.path.join(plugin_dir, name)
        try:
            lib = CDLL(path)
        except OSError as exc:
            errors.append(f"{path}: dlopen failed ({exc})")
            continue

        entry = getattr(lib, ENTRY_SYMBOL.decode(), None)
        if entry is None:
            # Not a Falcon plugin so; the loader skips it silently too.
            continue

        entry.restype = POINTER(falcon_plugin_manifest)
        entry.argtypes = [c_uint32]
        manifest_ptr = entry(FALCON_PLUGIN_ABI_VERSION)
        if not manifest_ptr:
            errors.append(f"{path}: entry returned null manifest")
            continue
        manifest = manifest_ptr.contents
        if not abi_compatible(manifest.abi_version):
            errors.append(f"{path}: ABI major mismatch")
            continue
        if not manifest.descriptors or not manifest.name or manifest.descriptor_count == 0:
            errors.append(f"{path}: incomplete manifest")
            continue

        host.set_host(lib)

        accepted_any = False
        lp = LoadedPlugin(path, lib, manifest)
        for i in range(manifest.descriptor_count):
            desc_ptr = manifest.descriptors[i]
            if not desc_ptr:
                continue
            desc = desc_ptr.contents
            if not abi_compatible(desc.abi_version) or not desc.service or not desc.name:
                continue
            kind = desc.kind
            service = desc.service
            # Mirror the loader's vtable pointer-presence checks.
            if kind == FALCON_SERVICE_CLOUD_STORAGE:
                svc = ctypes.cast(service, POINTER(falcon_cloud_service)).contents
                if svc.plugin_count and svc.create_plugin:
                    lp.descriptors.append((kind, service))
                    accepted_any = True
            elif kind == FALCON_SERVICE_RESOURCE_SEARCH:
                svc = ctypes.cast(service, POINTER(falcon_search_service)).contents
                if svc.load_config and svc.search_one:
                    lp.descriptors.append((kind, service))
                    accepted_any = True
            elif kind == FALCON_SERVICE_CONFIG_STORAGE:
                svc = ctypes.cast(service, POINTER(falcon_config_service)).contents
                if svc.create and svc.destroy and svc.initialize:
                    lp.descriptors.append((kind, service))
                    accepted_any = True

        if not accepted_any:
            errors.append(f"{path}: no usable service descriptor")
            continue
        loaded.append(lp)

    return loaded, errors


# ---- acceptance checks ------------------------------------------------------


def check_discovery(loaded, errors):
    found = {}
    for lp in loaded:
        for kind, _ in lp.descriptors:
            found.setdefault(kind, []).append(lp)
    return found


def check_cloud_flow(cloud_service_ptr, host):
    svc = ctypes.cast(cloud_service_ptr, POINTER(falcon_cloud_service)).contents
    svc.plugin_count.restype = c_uint32
    svc.plugin_count.argtypes = [c_void_p]
    svc.create_plugin.restype = c_void_p
    svc.create_plugin.argtypes = [c_void_p, c_uint32, POINTER(falcon_host_api)]
    count = svc.plugin_count(svc.service_data)
    if count == 0:
        return False, "cloud plugin_count == 0"

    # Lanzou is the first default plugin (index 0).
    handle = svc.create_plugin(svc.service_data, 0, byref(host.api))
    if not handle:
        return False, "create_plugin returned null"
    plugin = ctypes.cast(handle, POINTER(falcon_drive_plugin))

    url = "https://www.lanzoui.com/abc123"
    if not plugin.contents.can_handle(handle, cstr(url)):
        plugin.contents.destroy(handle)
        return False, f"can_handle({url}) == false"

    result = falcon_extraction_result()
    plugin.contents.extract_share_link(handle, cstr(url), cstr(""), byref(result))
    ok = result.recognized and result.file_count >= 1
    name = ""
    dl = ""
    if result.files:
        f0 = result.files[0]
        name = read_str(f0.name)
        dl = read_str(f0.download_url)
    plugin.contents.free_result(handle, byref(result))
    plugin.contents.destroy(handle)

    if not ok:
        return False, "extract_share_link not recognized"
    if not name or not dl:
        return False, f"parse incomplete name={name!r} dl={dl!r}"
    return True, f"{count} platforms; Lanzou -> name={name!r} dl={dl!r}"


SEARCH_CONFIG_JSON = json.dumps({
    "search_engines": [
        {
            "name": "canned",
            "base_url": "https://search.example/api",
            "search_path": "/q",
            "response_format": "json",
            "enabled": True,
            "weight": 1.0,
            "encoding": "utf-8",
            "delay_ms": 0,
            "selectors": {"title": "data.0.title"},
        }
    ]
}).encode("utf-8")


def check_search(search_service_ptr, host, tmpdir):
    svc = ctypes.cast(search_service_ptr, POINTER(falcon_search_service)).contents

    cfg_path = os.path.join(tmpdir, "search_engines.json")
    with open(cfg_path, "wb") as fh:
        fh.write(SEARCH_CONFIG_JSON)

    engines = falcon_search_engines()
    if not svc.load_config(svc.service_data, cstr(cfg_path), byref(engines)):
        return False, "load_config failed"
    if engines.count == 0 or not engines.items:
        svc.free_engines(svc.service_data, byref(engines))
        return False, "no engines parsed from config"

    engine = engines.items[0]

    # is_available hits base_url via stub HTTP (200 -> reachable).
    avail = svc.is_available(svc.service_data, byref(engine))

    # search_one against the canned JSON body.
    query = falcon_search_query()
    query.keyword = cstr("ubuntu iso")
    query.limit = 10
    results = falcon_search_results()
    svc.search_one(svc.service_data, byref(engine), byref(query), byref(results))
    hits = results.count

    svc.free_results(svc.service_data, byref(results))
    svc.free_engines(svc.service_data, byref(engines))

    if not avail:
        return False, "is_available false for reachable base_url"
    if hits <= 0:
        return False, "search_one returned 0 hits from canned JSON"
    return True, f"is_available=true; search_one hits={hits}"


def check_config(config_service_ptr, host, tmpdir):
    svc = ctypes.cast(config_service_ptr, POINTER(falcon_config_service)).contents

    db_path = os.path.join(tmpdir, "config.db")
    # A master password must be reasonable (>=8 chars, alpha+digit).
    password = "master-pass-1"
    name = "nas-credentials"
    access_key = "AKIA-EXAMPLE-0001"
    secret_key = "shhh-secret-value-2"

    # --- first session: create, initialize, save ---
    handle = svc.create(svc.service_data)
    if not handle:
        return False, "config create returned null"
    if not svc.initialize(handle, cstr(db_path), cstr(password)):
        svc.destroy(svc.service_data, handle)
        return False, "config initialize failed"

    cfg = falcon_cloud_config()
    cfg.name = cstr(name)
    cfg.provider = cstr("s3")
    cfg.access_key = cstr(access_key)
    cfg.secret_key = cstr(secret_key)
    cfg.region = cstr("us-east-1")
    cfg.bucket = cstr("falcon-backups")
    saved = svc.save_cloud_config(handle, byref(cfg))
    svc.destroy(svc.service_data, handle)
    if not saved:
        return False, "save_cloud_config returned false"

    # --- second session (restart): re-open the same db, read back ---
    handle2 = svc.create(svc.service_data)
    if not handle2:
        return False, "config re-create returned null"
    if not svc.initialize(handle2, cstr(db_path), cstr(password)):
        svc.destroy(svc.service_data, handle2)
        return False, "config re-initialize failed"

    out = falcon_cloud_config()
    got = svc.get_cloud_config(handle2, cstr(name), byref(out))
    got_name = read_str(out.name)
    got_access = read_str(out.access_key)
    got_secret = read_str(out.secret_key)
    got_provider = read_str(out.provider)
    svc.destroy(svc.service_data, handle2)

    if not got:
        return False, "get_cloud_config returned false after restart"
    if got_access != access_key or got_secret != secret_key:
        return False, (f"credential mismatch after restart: "
                       f"access={got_access!r} secret={got_secret!r}")
    if got_name != name or got_provider != "s3":
        return False, f"metadata mismatch name={got_name!r} provider={got_provider!r}"
    return True, (f"saved+restarted credential readback ok "
                  f"(name={got_name!r}, provider={got_provider!r})")


# ---- driver -----------------------------------------------------------------


def find_default_plugin_dir():
    """Locate a plugin dir from argv, env, or the extracted AppImage layout."""
    env = os.environ.get("FALCON_PLUGIN_DIR")
    if env:
        return env.split(":")[0]
    here = os.path.dirname(os.path.abspath(__file__))
    candidates = [
        os.path.join(here, "..", "build-desktop", "falcon", "plugins"),
        os.path.join(here, "..", "build", "falcon", "plugins"),
        os.path.join(here, "..", "falcon", "plugins"),
    ]
    for c in candidates:
        if os.path.isdir(c):
            return os.path.normpath(c)
    return None


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--plugins", help="plugin dir to inspect")
    parser.add_argument("--json", action="store_true", help="emit JSON report")
    args = parser.parse_args()

    plugin_dir = args.plugins or find_default_plugin_dir()
    report = {"plugin_dir": plugin_dir, "checks": {}, "errors": []}
    failed = False

    if not plugin_dir or not os.path.isdir(plugin_dir):
        report["errors"].append(f"plugin dir not found: {plugin_dir!r}")
        print(json.dumps(report, indent=2) if args.json else
              f"FAIL: plugin dir not found: {plugin_dir!r}")
        # Hard-exit, not `return 2`: __main__ calls main() bare, so a returned
        # code is discarded and Python exits 0 — a headless AppImage (no
        # plugin dir at all) would silently pass the nightly gate. Mirror the
        # os._exit pattern below, which already dodges interpreter-shutdown
        # segfaults from dlopen'd plugin teardown.
        sys.stdout.flush()
        os._exit(2)

    host = Host()
    loaded, errors = discover_plugins(plugin_dir, host)
    report["errors"].extend(errors)
    found = check_discovery(loaded, errors)

    expected = {
        FALCON_SERVICE_CLOUD_STORAGE: "cloud_storage",
        FALCON_SERVICE_RESOURCE_SEARCH: "resource_search",
        FALCON_SERVICE_CONFIG_STORAGE: "config_storage",
    }

    with tempfile.TemporaryDirectory(prefix="appimg-harness-") as tmpdir:
        # 1. discovery
        missing = [name for kind, name in expected.items() if kind not in found]
        disc_ok = not missing and not [e for e in errors if "no usable" in e]
        report["checks"]["discovery"] = {
            "ok": disc_ok,
            "found": sorted(KIND_NAMES.get(k, str(k)) for k in found),
            "missing": [expected[k] for k in missing if k in expected],
        }
        if not disc_ok:
            failed = True

        # 2. cloud flow
        if FALCON_SERVICE_CLOUD_STORAGE in found:
            ok, detail = check_cloud_flow(found[FALCON_SERVICE_CLOUD_STORAGE][0].descriptors[0][1], host)
        else:
            ok, detail = False, "cloud_storage plugin not discovered"
        report["checks"]["cloud_flow"] = {"ok": ok, "detail": detail}
        failed = failed or not ok

        # 3. resource search
        if FALCON_SERVICE_RESOURCE_SEARCH in found:
            ok, detail = check_search(found[FALCON_SERVICE_RESOURCE_SEARCH][0].descriptors[0][1], host, tmpdir)
        else:
            ok, detail = False, "resource_search plugin not discovered"
        report["checks"]["resource_search"] = {"ok": ok, "detail": detail}
        failed = failed or not ok

        # 4. config credential restart readback
        if FALCON_SERVICE_CONFIG_STORAGE in found:
            ok, detail = check_config(found[FALCON_SERVICE_CONFIG_STORAGE][0].descriptors[0][1], host, tmpdir)
        else:
            ok, detail = False, "config_storage plugin not discovered"
        report["checks"]["config_readback"] = {"ok": ok, "detail": detail}
        failed = failed or not ok

    report["ok"] = not failed

    if args.json:
        sys.stdout.write(json.dumps(report, indent=2) + "\n")
    else:
        print(f"plugin dir: {plugin_dir}")
        for name, res in report["checks"].items():
            mark = "PASS" if res["ok"] else "FAIL"
            print(f"  [{mark}] {name}: {res.get('detail') or res.get('found')}")
        if report["errors"]:
            print("errors:")
            for e in report["errors"]:
                print(f"  - {e}")
        print("RESULT: " + ("PASS" if not failed else "FAIL"))

    # Flush everything, then hard-exit. ctypes-owned CDLL handles and the
    # dlopen'd plugin libraries are torn down in an order that can segfault
    # during interpreter shutdown (callback trampolines freed before the
    # libs that reference them). The report is fully written by this point,
    # so bypass the crash-prone teardown and set the exit code directly.
    sys.stdout.flush()
    os._exit(0 if not failed else 1)


if __name__ == "__main__":
    main()
