/**
 * @file host_verify.c
 * @brief PLUGCAT-007 independent C11 host verifier for a dynamic protocol provider
 *
 * Loads a provider shared library via LoadLibraryA/dlopen, negotiates the pure
 * C11 ABI and verifies version negotiation, struct sizing, budgets, cancellation,
 * credentials and event callbacks without linking any Falcon C++ library.
 */
#include <falcon/abi/protocol_provider_abi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
typedef HMODULE pp_library;
static pp_library pp_load(const char* path) { return LoadLibraryA(path); }
static void* pp_symbol(pp_library lib, const char* name) {
    return (void*)(FARPROC)GetProcAddress(lib, name);
}
static void pp_unload(pp_library lib) { FreeLibrary(lib); }
#else
#  include <dlfcn.h>
typedef void* pp_library;
static pp_library pp_load(const char* path) {
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}
static void* pp_symbol(pp_library lib, const char* name) { return dlsym(lib, name); }
static void pp_unload(pp_library lib) { dlclose(lib); }
#endif

#define CHECK(expr, label)                                                     \
    do {                                                                       \
        if (!(expr)) {                                                         \
            fprintf(stderr, "PLUGCAT-007 FAIL: %s (line %d)\n", (label),       \
                    __LINE__);                                                 \
            return 1;                                                          \
        }                                                                      \
    } while (0)

typedef struct host_state {
    int credentials_valid;
    uint32_t event_count;
    uint32_t started_events;
    uint32_t progress_events;
    uint32_t cancelled_events;
    uint32_t error_events;
    uint32_t completed_events;
    uint64_t last_bytes;
} host_state;

static void FALCON_PP_CALL host_free(void* ptr) { free(ptr); }

static int32_t FALCON_PP_CALL credentials_acquire(
    void* handle, falcon_pp_credential_view* out) {
    static const uint8_t kToken[] = {0xde, 0xad, 0xbe, 0xef};
    host_state* state = (host_state*)handle;
    if (!state || !out || !state->credentials_valid) {
        return FALCON_PP_ERR_CREDENTIALS_EXPIRED;
    }
    out->data = kToken;
    out->size = (uint32_t)sizeof(kToken);
    return FALCON_PP_OK;
}

static void FALCON_PP_CALL credentials_release(
    void* handle, const falcon_pp_credential_view* view) {
    (void)handle;
    if (view && view->data && view->size > 0) {
        volatile uint8_t sink = 0;
        for (uint32_t i = 0; i < view->size; ++i) {
            sink ^= view->data[i];
        }
        (void)sink;
    }
}

static void FALCON_PP_CALL on_event(const falcon_pp_event* event, void* user_data) {
    host_state* state = (host_state*)user_data;
    if (!event || !state) return;
    state->event_count++;
    state->last_bytes = event->bytes_transferred;
    switch (event->kind) {
        case FALCON_PP_EVENT_STARTED: state->started_events++; break;
        case FALCON_PP_EVENT_PROGRESS: state->progress_events++; break;
        case FALCON_PP_EVENT_CANCELLED: state->cancelled_events++; break;
        case FALCON_PP_EVENT_ERROR: state->error_events++; break;
        case FALCON_PP_EVENT_COMPLETED: state->completed_events++; break;
        default: break;
    }
}

static void init_config(falcon_pp_session_config* cfg, host_state* state,
                        const falcon_pp_host_api* host, uint64_t stream_budget,
                        uint64_t output_budget) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->size = sizeof(*cfg);
    cfg->url.data = "mem://payload";
    cfg->url.size = (uint32_t)strlen(cfg->url.data);
    cfg->stream_budget_bytes = stream_budget;
    cfg->output_budget_bytes = output_budget;
    cfg->max_concurrency = 1;
    cfg->deadline_ms = 10000u;
    cfg->credentials_handle = state;
    cfg->host = host;
}

int main(int argc, char** argv) {
    const char* library_path = argc > 1 ? argv[1] : "minimal_provider";
    pp_library lib = pp_load(library_path);
    CHECK(lib != NULL, "load provider shared library");

    falcon_pp_query_fn query = (falcon_pp_query_fn)pp_symbol(lib, "falcon_pp_query");
    CHECK(query != NULL, "resolve falcon_pp_query");

    host_state state;
    memset(&state, 0, sizeof(state));
    state.credentials_valid = 1;
    falcon_pp_host_api host;
    memset(&host, 0, sizeof(host));
    host.size = sizeof(host);
    host.abi_version = FALCON_PP_ABI_VERSION;
    host.host_free = host_free;
    host.credentials_acquire = credentials_acquire;
    host.credentials_release = credentials_release;

    const falcon_pp_provider_v1* provider = NULL;
    CHECK(query(0x00020000u, &host, &provider) == FALCON_PP_ERR_INCOMPATIBLE_ABI,
          "reject incompatible ABI major");
    CHECK(provider == NULL, "no provider exported on ABI mismatch");
    CHECK(query(FALCON_PP_ABI_VERSION, &host, &provider) == FALCON_PP_OK,
          "negotiate ABI v1");
    CHECK(provider != NULL && provider->size >= sizeof(falcon_pp_provider_v1),
          "provider struct size");
    CHECK(provider->abi_version == FALCON_PP_ABI_VERSION, "provider ABI version");
    CHECK((provider->capabilities & FALCON_PP_CAP_RANDOM_ACCESS) != 0 &&
              (provider->capabilities & FALCON_PP_CAP_CREDENTIALS) != 0 &&
              (provider->capabilities & FALCON_PP_CAP_EVENT_CALLBACKS) != 0,
          "provider capabilities");

    falcon_pp_callbacks callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.size = sizeof(callbacks);
    callbacks.on_event = on_event;
    callbacks.user_data = &state;

    falcon_pp_session_config cfg;
    init_config(&cfg, &state, &host, 256u, 256u);
    falcon_pp_session* session = NULL;
    CHECK(provider->create_session(&cfg, callbacks, &state, &session) == FALCON_PP_OK,
          "create session");
    CHECK(session != NULL, "session handle");

    falcon_pp_session_config small_cfg = cfg;
    small_cfg.size = 4u;
    falcon_pp_session* rejected = NULL;
    CHECK(provider->create_session(&small_cfg, callbacks, &state, &rejected) ==
              FALCON_PP_ERR_INVALID_ARGUMENT,
          "reject undersized config struct");

    falcon_pp_session_config bad_cfg = cfg;
    bad_cfg.url.data = "http://example.invalid/file";
    bad_cfg.url.size = (uint32_t)strlen(bad_cfg.url.data);
    CHECK(provider->create_session(&bad_cfg, callbacks, &state, &rejected) ==
              FALCON_PP_ERR_UNSUPPORTED_PROTOCOL,
          "reject unsupported protocol");

    CHECK(provider->start(session) == FALCON_PP_OK, "start session");
    CHECK(provider->start(session) == FALCON_PP_ERR_INVALID_STATE,
          "reject duplicate start");

    uint8_t buffer[32];
    uint32_t bytes_read = 0;
    falcon_pp_read_request req;
    memset(&req, 0, sizeof(req));
    req.size = sizeof(req);
    req.offset = 0;
    req.max_bytes = sizeof(buffer);
    req.generation = 1u;
    req.expected_version = 1u;
    CHECK(provider->read_at(session, &req, buffer, sizeof(buffer), &bytes_read) ==
              FALCON_PP_OK && bytes_read == sizeof(buffer),
          "read_at payload");
    for (uint32_t i = 0; i < sizeof(buffer); ++i) {
        CHECK(buffer[i] == (uint8_t)((i * 31u + 7u) & 0xffu), "payload bytes");
    }

    falcon_pp_session_stats stats;
    memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    CHECK(provider->statistics(session, &stats) == FALCON_PP_OK &&
              stats.bytes_read == 32u && stats.upstream_requests == 1u,
          "session statistics");
    CHECK(state.progress_events >= 1u && state.event_count >= 1u,
          "progress events emitted");

    falcon_pp_session_config out_cfg;
    init_config(&out_cfg, &state, &host, 256u, 16u);
    falcon_pp_session* out_session = NULL;
    CHECK(provider->create_session(&out_cfg, callbacks, &state, &out_session) ==
              FALCON_PP_OK, "create output-budget session");
    CHECK(provider->start(out_session) == FALCON_PP_OK, "start output-budget session");
    uint32_t denied_read = 0xdeadbeefu;
    CHECK(provider->read_at(out_session, &req, buffer, sizeof(buffer),
                            &denied_read) == FALCON_PP_ERR_BUDGET_EXCEEDED,
          "enforce output budget");
    CHECK(denied_read == 0xdeadbeefu, "zero side effect on budget denial");
    CHECK(provider->statistics(out_session, &stats) == FALCON_PP_OK &&
              stats.bytes_read == 0u,
          "budget denial leaves stats unchanged");
    provider->destroy_session(out_session);

    falcon_pp_session_config stream_cfg;
    init_config(&stream_cfg, &state, &host, 16u, 256u);
    falcon_pp_session* stream_session = NULL;
    CHECK(provider->create_session(&stream_cfg, callbacks, &state,
                                   &stream_session) == FALCON_PP_OK,
          "create stream-budget session");
    CHECK(provider->start(stream_session) == FALCON_PP_OK, "start stream session");
    CHECK(provider->read_at(stream_session, &req, buffer, sizeof(buffer),
                            &denied_read) == FALCON_PP_ERR_BUDGET_EXCEEDED,
          "enforce stream budget");
    provider->destroy_session(stream_session);

    CHECK(provider->cancel(session, 2u) == FALCON_PP_OK, "cancel generation 2");
    CHECK(provider->cancel(session, 2u) == FALCON_PP_OK, "cancel is idempotent");
    CHECK(provider->statistics(session, &stats) == FALCON_PP_OK &&
              stats.cancel_count == 1u,
          "single cancel event counted");
    CHECK(state.cancelled_events == 1u, "cancel event delivered");
    req.generation = 2u;
    CHECK(provider->read_at(session, &req, buffer, sizeof(buffer), &bytes_read) ==
              FALCON_PP_ERR_CANCELLED,
          "stale generation rejected");
    req.generation = 3u;
    CHECK(provider->read_at(session, &req, buffer, sizeof(buffer), &bytes_read) ==
              FALCON_PP_OK,
          "new generation accepted after cancel");

    state.credentials_valid = 0;
    CHECK(provider->read_at(session, &req, buffer, sizeof(buffer), &bytes_read) ==
              FALCON_PP_ERR_CREDENTIALS_EXPIRED,
          "expired credentials rejected");
    CHECK(state.error_events == 1u, "credential error event delivered");
    state.credentials_valid = 1;

    CHECK(provider->statistics(session, &stats) == FALCON_PP_OK &&
              stats.bytes_read == 64u && stats.error_count == 1u,
          "final statistics");
    provider->destroy_session(session);
    CHECK(state.completed_events == 3u, "completion events for all three sessions");
    provider->shutdown();
    pp_unload(lib);
    printf("PLUGCAT-007 minimal provider verification PASS: ABI v1, "
           "events=%u, bytes=%llu\n",
           state.event_count, (unsigned long long)stats.bytes_read);
    return 0;
}
