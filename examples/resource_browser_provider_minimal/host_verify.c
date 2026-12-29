/**
 * @file host_verify.c
 * @brief PLUGCAT-008 independent C11 host verifier for a resource-browser provider
 *
 * Loads a provider shared library via LoadLibraryA/dlopen, brokers secrets and
 * HTTP GET through falcon_rb_host_api and verifies pagination, metadata,
 * cancellation, error codes, memory ownership and event callbacks without
 * linking any Falcon C++ library.
 */
#include <falcon/abi/resource_browser_provider_abi.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#  include <windows.h>
typedef HMODULE rb_library;
static rb_library rb_load(const char* path) { return LoadLibraryA(path); }
static void* rb_symbol(rb_library lib, const char* name) {
    return (void*)(FARPROC)GetProcAddress(lib, name);
}
static void rb_unload(rb_library lib) { FreeLibrary(lib); }
#else
#  include <dlfcn.h>
typedef void* rb_library;
static rb_library rb_load(const char* path) {
    return dlopen(path, RTLD_NOW | RTLD_LOCAL);
}
static void* rb_symbol(rb_library lib, const char* name) { return dlsym(lib, name); }
static void rb_unload(rb_library lib) { dlclose(lib); }
#endif

#define CHECK(expr, label)                                                     \
    do {                                                                       \
        if (!(expr)) {                                                         \
            fprintf(stderr, "PLUGCAT-008 FAIL: %s (line %d)\n", (label),       \
                    __LINE__);                                                 \
            return 1;                                                          \
        }                                                                      \
    } while (0)

#define LIT_BYTES(lit) ((falcon_rb_bytes){(lit), (uint32_t)(sizeof(lit) - 1u)})

typedef struct secret_state {
    int mode; /* 0 = valid, 1 = expired, 2 = wrong token */
    uint32_t acquire_calls;
    uint32_t release_calls;
} secret_state;

typedef struct network_state {
    uint32_t get_calls;
    uint32_t release_calls;
    int32_t status_code;
} network_state;

typedef struct event_state {
    uint32_t event_count;
    uint32_t started_events;
    uint32_t page_events;
    uint32_t cancelled_events;
    uint32_t error_events;
    uint32_t completed_events;
} event_state;

static void FALCON_RB_CALL host_free(void* ptr) { free(ptr); }

static int32_t FALCON_RB_CALL secret_acquire(
    void* handle, falcon_rb_secret_view* out) {
    static const uint8_t kValid[] = {'v', 'a', 'l', 'i', 'd', '-', 't', 'o', 'k', 'e', 'n'};
    static const uint8_t kWrong[] = {'w', 'r', 'o', 'n', 'g'};
    secret_state* s = (secret_state*)handle;
    if (!s || !out) return FALCON_RB_ERR_INVALID_ARGUMENT;
    s->acquire_calls++;
    if (s->mode == 1) return FALCON_RB_ERR_SECRET_EXPIRED;
    out->data = s->mode == 2 ? kWrong : kValid;
    out->size = s->mode == 2 ? (uint32_t)sizeof(kWrong) : (uint32_t)sizeof(kValid);
    return FALCON_RB_OK;
}

static void FALCON_RB_CALL secret_release(
    void* handle, const falcon_rb_secret_view* view) {
    secret_state* s = (secret_state*)handle;
    if (s) s->release_calls++;
    if (view && view->data && view->size > 0) {
        volatile uint8_t sink = 0;
        for (uint32_t i = 0; i < view->size; ++i) sink ^= view->data[i];
        (void)sink;
    }
}

static int32_t FALCON_RB_CALL network_get(
    void* handle, const falcon_rb_bytes* url,
    const falcon_rb_bytes* authorization_header,
    uint32_t timeout_ms, falcon_rb_http_response* out_response) {
    network_state* n = (network_state*)handle;
    (void)authorization_header;
    (void)timeout_ms;
    if (!n || !url || !out_response ||
        out_response->size < sizeof(falcon_rb_http_response)) {
        return FALCON_RB_ERR_INVALID_ARGUMENT;
    }
    n->get_calls++;
    char* body = (char*)malloc(3u);
    if (!body) return FALCON_RB_ERR_IO;
    memcpy(body, "ok", 2u);
    out_response->status_code = n->status_code;
    out_response->body.data = body;
    out_response->body.size = 2u;
    return FALCON_RB_OK;
}

static void FALCON_RB_CALL network_release(
    void* handle, falcon_rb_http_response* response) {
    network_state* n = (network_state*)handle;
    if (n) n->release_calls++;
    if (response && response->body.data) {
        free((void*)response->body.data);
        response->body.data = NULL;
        response->body.size = 0;
    }
}

static void FALCON_RB_CALL on_event(const falcon_rb_event* event, void* user_data) {
    event_state* e = (event_state*)user_data;
    if (!event || !e) return;
    e->event_count++;
    switch (event->kind) {
        case FALCON_RB_EVENT_STARTED: e->started_events++; break;
        case FALCON_RB_EVENT_PAGE: e->page_events++; break;
        case FALCON_RB_EVENT_CANCELLED: e->cancelled_events++; break;
        case FALCON_RB_EVENT_ERROR: e->error_events++; break;
        case FALCON_RB_EVENT_COMPLETED: e->completed_events++; break;
        default: break;
    }
}

static int bytes_eq(falcon_rb_bytes view, const char* expected) {
    const uint32_t len = (uint32_t)strlen(expected);
    return view.data != NULL && view.size == len &&
           memcmp(view.data, expected, len) == 0;
}

int main(int argc, char** argv) {
    const char* library_path = argc > 1 ? argv[1] : "minimal_provider";
    rb_library lib = rb_load(library_path);
    CHECK(lib != NULL, "load provider shared library");
    falcon_rb_query_fn query = (falcon_rb_query_fn)rb_symbol(lib, "falcon_rb_query");
    CHECK(query != NULL, "resolve falcon_rb_query");

    secret_state secrets = {0, 0, 0};
    network_state network = {0, 0, 200};
    event_state events = {0, 0, 0, 0, 0, 0};
    falcon_rb_host_api host;
    memset(&host, 0, sizeof(host));
    host.size = sizeof(host);
    host.abi_version = FALCON_RB_ABI_VERSION;
    host.host_free = host_free;
    host.secret_acquire = secret_acquire;
    host.secret_release = secret_release;
    host.network_get = network_get;
    host.network_release = network_release;

    const falcon_rb_provider_v1* provider = NULL;
    CHECK(query(0x00020000u, &host, &provider) == FALCON_RB_ERR_INCOMPATIBLE_ABI,
          "reject incompatible ABI major");
    CHECK(provider == NULL, "no provider exported on ABI mismatch");
    CHECK(query(FALCON_RB_ABI_VERSION, &host, &provider) == FALCON_RB_OK,
          "negotiate ABI v1");
    CHECK(provider != NULL && provider->size >= sizeof(falcon_rb_provider_v1),
          "provider struct size");
    CHECK(provider->abi_version == FALCON_RB_ABI_VERSION, "provider ABI version");
    CHECK((provider->capabilities & FALCON_RB_CAP_PAGINATION) != 0 &&
              (provider->capabilities & FALCON_RB_CAP_METADATA) != 0 &&
              (provider->capabilities & FALCON_RB_CAP_SECRETS) != 0 &&
              (provider->capabilities & FALCON_RB_CAP_HOST_NETWORK) != 0 &&
              (provider->capabilities & FALCON_RB_CAP_CANCEL) != 0,
          "provider capabilities");

    falcon_rb_callbacks callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.size = sizeof(callbacks);
    callbacks.on_event = on_event;
    callbacks.user_data = &events;

    falcon_rb_browser_config cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.size = sizeof(cfg);
    cfg.url = LIT_BYTES("memfs://root");
    cfg.secret_handle = &secrets;
    cfg.network_handle = &network;
    cfg.host = &host;
    cfg.max_page_entries = 2u;
    cfg.timeout_ms = 500u;

    falcon_rb_browser* browser = NULL;
    falcon_rb_browser_config small_cfg = cfg;
    small_cfg.size = 4u;
    CHECK(provider->create_browser(&small_cfg, callbacks, &events, &browser) ==
              FALCON_RB_ERR_INVALID_ARGUMENT,
          "reject undersized config struct");
    falcon_rb_browser_config bad_cfg = cfg;
    bad_cfg.url = LIT_BYTES("http://example.invalid");
    CHECK(provider->create_browser(&bad_cfg, callbacks, &events, &browser) ==
              FALCON_RB_ERR_UNSUPPORTED_SCHEME,
          "reject unsupported scheme");
    CHECK(provider->create_browser(&cfg, callbacks, &events, &browser) == FALCON_RB_OK &&
              browser != NULL,
          "create browser");

    secrets.mode = 1;
    CHECK(provider->connect(browser) == FALCON_RB_ERR_SECRET_EXPIRED,
          "expired secret rejected");
    secrets.mode = 2;
    CHECK(provider->connect(browser) == FALCON_RB_ERR_AUTH_REJECTED,
          "wrong secret rejected");
    secrets.mode = 0;
    network.status_code = 503;
    CHECK(provider->connect(browser) == FALCON_RB_ERR_IO,
          "host network failure rejected");
    CHECK(network.get_calls == 1u && network.release_calls == 1u,
          "host network response released on failure");
    network.status_code = 200;
    CHECK(provider->connect(browser) == FALCON_RB_OK, "connect succeeds");
    CHECK(provider->connect(browser) == FALCON_RB_ERR_INVALID_STATE,
          "reject duplicate connect");

    falcon_rb_list_request req;
    memset(&req, 0, sizeof(req));
    req.size = sizeof(req);
    req.path = LIT_BYTES("/");
    req.max_entries = 2u;
    req.generation = 1u;
    req.include_metadata = 1u;
    falcon_rb_list_page page;
    memset(&page, 0, sizeof(page));
    page.size = sizeof(page);
    CHECK(provider->list(browser, &req, &page) == FALCON_RB_OK &&
              page.entry_count == 2u && page.truncated == 1u,
          "first page");
    CHECK(page.entries != NULL && bytes_eq(page.entries[0].name, "README.txt") &&
              page.entries[0].resource_type == FALCON_RB_TYPE_FILE &&
              page.entries[0].content_size_bytes == 128u &&
              page.entries[0].metadata_count == 1u,
          "entry metadata");
    CHECK(bytes_eq(page.next_page_token, "2"), "next page token");
    provider->provider_free((void*)page.entries);

    req.page_token = LIT_BYTES("2");
    memset(&page, 0, sizeof(page));
    page.size = sizeof(page);
    CHECK(provider->list(browser, &req, &page) == FALCON_RB_OK, "second page rc");
    CHECK(page.entry_count == 1u && page.truncated == 0u, "second page count");
    CHECK(page.entries != NULL && bytes_eq(page.entries[0].name, "guide.md"),
          "second page entry");
    CHECK(bytes_eq(page.next_page_token, ""), "second page terminal token");
    provider->provider_free((void*)page.entries);

    req.page_token.data = NULL;
    req.page_token.size = 0;
    req.max_entries = 3u;
    CHECK(provider->list(browser, &req, &page) ==
              FALCON_RB_ERR_PAGE_LIMIT_EXCEEDED,
          "reject oversized page request");

    falcon_rb_stat_request stat_req;
    memset(&stat_req, 0, sizeof(stat_req));
    stat_req.size = sizeof(stat_req);
    stat_req.path = LIT_BYTES("/docs/guide.md");
    stat_req.generation = 1u;
    falcon_rb_entry entry;
    memset(&entry, 0, sizeof(entry));
    entry.size = sizeof(entry);
    CHECK(provider->stat(browser, &stat_req, &entry) == FALCON_RB_OK &&
              entry.resource_type == FALCON_RB_TYPE_FILE && entry.content_size_bytes == 512u &&
              bytes_eq(entry.etag, "etag-guide"),
          "stat entry");
    stat_req.path = LIT_BYTES("/missing");
    CHECK(provider->stat(browser, &stat_req, &entry) == FALCON_RB_ERR_IO,
          "stat missing entry");

    CHECK(provider->cancel(browser, 2u) == FALCON_RB_OK, "cancel generation 2");
    CHECK(provider->cancel(browser, 2u) == FALCON_RB_OK, "cancel idempotent");
    CHECK(events.cancelled_events == 1u, "cancel event delivered");
    req.generation = 2u;
    req.max_entries = 2u;
    CHECK(provider->list(browser, &req, &page) == FALCON_RB_ERR_CANCELLED,
          "stale list generation rejected");
    stat_req.generation = 2u;
    stat_req.path = LIT_BYTES("/README.txt");
    CHECK(provider->stat(browser, &stat_req, &entry) == FALCON_RB_ERR_CANCELLED,
          "stale stat generation rejected");
    req.generation = 3u;
    memset(&page, 0, sizeof(page));
    page.size = sizeof(page);
    CHECK(provider->list(browser, &req, &page) == FALCON_RB_OK,
          "new generation accepted after cancel");
    provider->provider_free((void*)page.entries);

    falcon_rb_browser_stats stats;
    memset(&stats, 0, sizeof(stats));
    stats.size = sizeof(stats);
    CHECK(provider->statistics(browser, &stats) == FALCON_RB_OK, "statistics rc");
    CHECK(stats.list_calls == 3u, "list call count");
    CHECK(stats.stat_calls == 1u, "stat call count");
    CHECK(stats.entries_returned == 5u, "entries returned count");
    CHECK(stats.cancel_count == 1u, "cancel count");
    CHECK(stats.error_count == 5u, "error count");
    CHECK(secrets.acquire_calls == secrets.release_calls + 1u &&
              events.error_events == 4u,
          "every acquired secret released; error events emitted");
    provider->destroy_browser(browser);
    CHECK(events.completed_events == 1u, "completion event delivered");
    provider->shutdown();
    rb_unload(lib);
    printf("PLUGCAT-008 minimal provider verification PASS: ABI v1, "
           "events=%u, entries=%u\n",
           events.event_count, stats.entries_returned);
    return 0;
}
