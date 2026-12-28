# Architecture

The Qt desktop app, CLI and daemon use the same C++ download factory. `falcon::create_download_engine()` registers the protocols enabled in the build. Hosts can add device connections, remote resources and services as needed.

## Library dependencies

```text
Desktop (local), CLI, Daemon
    └── Falcon::download
        ├── Falcon::protocols ──→ Falcon::core
        └── Falcon::core ───────→ Falcon::scheduler

Desktop (remote) → RPC client → Daemon → engine / SQLite
Device features  → Falcon::connects
```

## Task execution

1. Call `add_task` to create a task and `start_task` to enqueue it. TaskManager delegates work to Scheduler.
2. The registry selects a protocol. Each attempt creates a TransferSession with flow, bandwidth and write budgets.
3. Session events carry an attempt generation and sequence. Asynchronous listeners have separate ordering and shutdown constraints. Durable state and recovery are still under review.
4. The local desktop backend reads the engine. Remote tasks and files stay on the daemon host. The desktop reads snapshots over WebSocket RPC. SQLite, MCP and Swarm integration depend on the daemon configuration.

## Capability boundaries

The common libraries provide the RPC client, WebSocket framing and daemon utilities. Task file operations live in `libs/task_files`. Device pairing, resource browsing and accounts are optional. A whole-file digest does not independently verify each block.

The public download entry point is C++. Mobile bindings, OS background transfers, player data sources, managed distribution and package acceleration remain proposals. The C ABI below applies to drive plugins. See the [download API](../api/) and [protocol extensions](./plugins).

## Plugin ABI Boundary

The plugin boundary is the stable C header `libs/core/include/falcon/abi/drive_api.h`
(C11-compatible; no C++, no STL, no third-party headers). Third-party cloud-drive plugins
only need to include this header and export `falcon_plugin_entry` with an optional `falcon_plugin_set_host`; they do not link `falcon_drives`.

### Extension models and ownership

The word “plugin” appears in three directory trees, but they are different extension
models and must not be treated as one ABI:

| Location | Contract and registration | Versioning | Lifetime |
| --- | --- | --- | --- |
| `libs/protocols/plugins/` | The factory registers built-in implementations. New protocols use ITransferProtocol and TransferSession. | Build together with the host. | The registry owns implementations. Each attempt has its own session. |
| `libs/storage/plugins/` | In-tree C++ `IResourceBrowser` providers, compiled into `falcon_storage` when their feature and dependencies are enabled; `BrowserFactory` registers built-ins once and creates owned instances. | No runtime plugin version. C++ interface changes require rebuilding the library and consumers together. | `BrowserFactory` owns factory callbacks; each caller owns its `unique_ptr<IResourceBrowser>`. These providers are not runtime-loaded modules. |
| `plugins/drives/` | Runtime `MODULE` libraries implementing the C11 contract in `falcon/abi/drive_api.h`; export `falcon_plugin_entry` and optionally accept `falcon_plugin_set_host`. `PluginLoader` validates manifests and service tables. | `abi_version` major is checked at load time. Append compatible fields and query optional capabilities through `extension(id)`; raise `FALCON_PLUGIN_ABI_MAJOR` for breaking changes. Descriptor `version` is the provider version, not the ABI version. | The process-wide `PluginLoader` owns native library handles. Set host services before first access. Destroy all instances and release service/descriptor pointers before `PluginLoader::reload()` or process shutdown. |

`libs/protocols/plugins/` and `libs/storage/plugins/` are deliberately source directories,
not dynamic plugin packages. Their implementations need the in-process C++ engine or
storage contracts and are built in lockstep. `plugins/drives/` crosses a separately
versioned C boundary so third-party providers can be distributed independently. Keep
these directory boundaries unless a provider's actual ABI and dependency model changes.

### Discovery and loading

The facade discovers plugins at startup (or on `PluginLoader::reload()`) from:
1. `FALCON_PLUGIN_DIR` (cross-platform path list),
2. `<exe dir>/falcon/plugins` and `<exe dir>/plugins`,
3. the compile-time install directory (`FALCON_PLUGIN_DEFAULT_DIR`).

The entry point and optional host setter are

```c
const falcon_plugin_manifest* falcon_plugin_entry(uint32_t abi_version);
void falcon_plugin_set_host(const falcon_host_api* host);
```

`falcon_plugin_entry` returns a static manifest with one or more service descriptors.
The loader checks `FALCON_PLUGIN_ABI_COMPATIBLE()` (major version only), requires a stable
name and a complete service table, and calls `falcon_plugin_set_host` when exported. Failures are collected in `PluginLoader::errors()` instead of
terminating the process; the facade then degrades to "custom plugins only" (cloud),
"no engines" (search), or "not initialized" (config).

### Dynamic distribution and plugin marketplace

The `plugins/drives` C ABI is the boundary for independently distributed cloud-drive
and resource-search plugins. `libs/storage/plugins` and `libs/protocols/plugins`
remain in-tree C++ implementations and are not compatible marketplace binaries.

The repository already contains signed manifest verification, package hash and ABI
checks, staging and removal of installed files, a separate updater executable, permission
storage/gating, and a desktop install flow for local signed indexes. Remote catalog
browsing and the end-to-end desktop install/update UX are still open. The proposed
catalog, package schema, trust model and phased acceptance criteria are in the
[plugin catalog design](https://github.com/cuihairu/falcon/blob/main/docs/design/plugin-marketplace.zh.md). Newly downloaded native
libraries are staged for a later process start rather than loaded into the running
process.

### Stability rules

- Cross-boundary data uses only fixed-width integers, pointers, and `falcon_str` /
  `falcon_kv` / `{ptr,count}` POD views. No `std::string`, `vector`, `map`, or C++ classes.
- Memory allocated by a plugin and handed to the host uses `host->allocate` and is
  released through `host->deallocate` or the service's `free_*` callback. No `malloc`/`free`
  or `new`/`delete` mismatch can occur across CRTs.
- Each ABI struct starts with `abi_version`; minor additions append at the end. New
  capabilities are queried through `extension(id)` rather than by growing a vtable.
- Breaking changes raise `FALCON_PLUGIN_ABI_MAJOR`; incompatible plugins are rejected.

### Author helpers and the role of macros

`falcon/abi/marshal.hpp` and `falcon/abi/plugin_helpers.hpp` are **inside-the-boundary**,
header-only helpers; they are not part of the ABI. They provide `view/copy`,
`StringArena::allocate<T>()`, the `HostApi` injection slot, `ArenaRegistry` (one arena per
output address), `fill_kv_array()`, `invoke_or/invoke_void()` exception shielding, and
`FALCON_PLUGIN_DEFINE_ENTRY*()` for generating the two entry symbols.

Macros are limited to that export boilerplate. ABI structs, vtable fields, memory
ownership, and lifetimes remain explicit in the C header; no macro hides them. A third
party can therefore implement a plugin from the C header alone, or use the helper box to
avoid repetitive boilerplate, without smuggling C++ types back across the boundary.
On Windows, export the symbols with `WINDOWS_EXPORT_ALL_SYMBOLS` or a `.def` file.

### Services and host capabilities

Three services are defined: `FALCON_SERVICE_CLOUD_STORAGE`, `FALCON_SERVICE_RESOURCE_SEARCH`,
and `FALCON_SERVICE_CONFIG_STORAGE`. The built-in plugins in `plugins/drives/` implement
these same ABI tables by adapting their internal C++ implementations.

`falcon_host_api` is the **reverse direction**: the host passes its capabilities into the
plugin. It exposes `allocate`/`deallocate`, `http_get`/`http_post`, `log`, and `extension`.
The HTTP callbacks are implemented by `falcon_protocols` using its existing curl dependency
(`libs/protocols/src/host_api.cpp`) and injected by the desktop application before any
plugin loads. Plugins can use these callbacks for HTTP requests.

Because `falcon::detail` injection state is `inline` static, each DLL has its own copy.
Tests that drive plugin-internal failure paths call `set_injection` on the C ABI config
service rather than `falcon::detail::ScopedInjection` in the test executable.
