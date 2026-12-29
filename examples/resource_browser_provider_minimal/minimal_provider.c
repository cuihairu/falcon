/**
 * @file minimal_provider.c
 * @brief PLUGCAT-008 independent third-party minimal C11 resource-browser provider
 *
 * Implements a read-only memfs:// browser against
 * falcon/abi/resource_browser_provider_abi.h without linking any Falcon C++
 * library. Demonstrates host-brokered secrets and network capability,
 * pagination, metadata, generation cancellation and provider-owned page memory.
 */
#include <falcon/abi/resource_browser_provider_abi.h>

#include <stdlib.h>
#include <string.h>

#define B(lit) {(lit), (uint32_t)(sizeof(lit) - 1u)}

static const falcon_rb_pair kReadmeMeta[] = {
    {B("sha256"), B("e3b0c44298fc1c149afbf4c8996fb924")},
};
static const falcon_rb_pair kGuideMeta[] = {
    {B("category"), B("docs")},
};

static const falcon_rb_entry kEntries[] = {
    {sizeof(falcon_rb_entry), B("README.txt"), B("/README.txt"),
     FALCON_RB_TYPE_FILE, 128u, 1700000000u, B("etag-readme"),
     B("text/plain"), 1u, kReadmeMeta},
    {sizeof(falcon_rb_entry), B("docs"), B("/docs"),
     FALCON_RB_TYPE_DIRECTORY, 0u, 1700000000u, B(""), B(""), 0u, NULL},
    {sizeof(falcon_rb_entry), B("guide.md"), B("/docs/guide.md"),
     FALCON_RB_TYPE_FILE, 512u, 1700000100u, B("etag-guide"),
     B("text/markdown"), 1u, kGuideMeta},
};
#define ENTRY_COUNT 3u

typedef struct mem_browser {
    falcon_rb_browser_config config;
    falcon_rb_callbacks callbacks;
    uint64_t cancelled_generation;
    int connected;
    falcon_rb_browser_stats stats;
} mem_browser;

static void emit(const mem_browser* b, int32_t kind, uint64_t generation,
                 uint32_t entry_count, int32_t status_code) {
    if (!b->callbacks.on_event) return;
    falcon_rb_event event;
    event.size = sizeof(event);
    event.kind = kind;
    event.generation = generation;
    event.entry_count = entry_count;
    event.status_code = status_code;
    b->callbacks.on_event(&event, b->callbacks.user_data);
}

static int32_t check_secret(const mem_browser* b, uint64_t generation) {
    if (!b->config.secret_handle) return FALCON_RB_OK;
    static const uint8_t kValidToken[] = {'v', 'a', 'l', 'i', 'd', '-', 't', 'o', 'k', 'e', 'n'};
    falcon_rb_secret_view view = {NULL, 0};
    const int32_t rc = b->config.host->secret_acquire(
        b->config.secret_handle, &view);
    if (rc != FALCON_RB_OK) return FALCON_RB_ERR_SECRET_EXPIRED;
    int ok = view.data != NULL && view.size == sizeof(kValidToken) &&
             memcmp(view.data, kValidToken, sizeof(kValidToken)) == 0;
    b->config.host->secret_release(b->config.secret_handle, &view);
    if (!ok) {
        emit(b, FALCON_RB_EVENT_ERROR, generation, 0, FALCON_RB_ERR_AUTH_REJECTED);
        return FALCON_RB_ERR_AUTH_REJECTED;
    }
    return FALCON_RB_OK;
}

static int32_t FALCON_RB_CALL create_browser(
    const falcon_rb_browser_config* config,
    falcon_rb_callbacks callbacks,
    void* user_data,
    falcon_rb_browser** out_browser) {
    if (!config || config->size < sizeof(falcon_rb_browser_config) ||
        !out_browser || !config->host ||
        config->host->size < sizeof(falcon_rb_host_api) ||
        callbacks.size < sizeof(falcon_rb_callbacks) ||
        config->max_page_entries == 0 || config->timeout_ms == 0) {
        return FALCON_RB_ERR_INVALID_ARGUMENT;
    }
    if (!config->url.data || config->url.size < 7 ||
        memcmp(config->url.data, "memfs://", 8) != 0) {
        return FALCON_RB_ERR_UNSUPPORTED_SCHEME;
    }
    mem_browser* b = (mem_browser*)calloc(1, sizeof(mem_browser));
    if (!b) return FALCON_RB_ERR_IO;
    b->config = *config;
    b->callbacks = callbacks;
    b->callbacks.user_data = user_data;
    b->stats.size = sizeof(b->stats);
    *out_browser = (falcon_rb_browser*)b;
    emit(b, FALCON_RB_EVENT_STARTED, 0, 0, FALCON_RB_OK);
    return FALCON_RB_OK;
}

static int32_t FALCON_RB_CALL connect(falcon_rb_browser* browser) {
    mem_browser* b = (mem_browser*)browser;
    if (!b) return FALCON_RB_ERR_INVALID_ARGUMENT;
    if (b->connected) return FALCON_RB_ERR_INVALID_STATE;
    const int32_t secret_rc = check_secret(b, 0);
    if (secret_rc != FALCON_RB_OK) {
        b->stats.error_count++;
        return secret_rc;
    }
    if (b->config.network_handle) {
        const falcon_rb_bytes status_url = B("memfs://status");
        falcon_rb_http_response resp;
        memset(&resp, 0, sizeof(resp));
        resp.size = sizeof(resp);
        const int32_t rc = b->config.host->network_get(
            b->config.network_handle, &status_url, NULL,
            b->config.timeout_ms, &resp);
        if (rc != FALCON_RB_OK || resp.status_code != 200) {
            b->config.host->network_release(b->config.network_handle, &resp);
            b->stats.error_count++;
            emit(b, FALCON_RB_EVENT_ERROR, 0, 0, FALCON_RB_ERR_IO);
            return FALCON_RB_ERR_IO;
        }
        b->config.host->network_release(b->config.network_handle, &resp);
    }
    b->connected = 1;
    emit(b, FALCON_RB_EVENT_STARTED, 1, 0, FALCON_RB_OK);
    return FALCON_RB_OK;
}

static uint32_t parse_index(falcon_rb_bytes token) {
    if (token.data == NULL || token.size == 0) return 0u;
    if (token.size > 1u) return ENTRY_COUNT + 1u;
    if (token.data[0] >= '0' && token.data[0] <= '9') {
        return (uint32_t)(token.data[0] - '0');
    }
    return ENTRY_COUNT + 1u;
}

static int32_t FALCON_RB_CALL list(falcon_rb_browser* browser,
                                   const falcon_rb_list_request* request,
                                   falcon_rb_list_page* out_page) {
    mem_browser* b = (mem_browser*)browser;
    if (!b || !request || request->size < sizeof(falcon_rb_list_request) ||
        !out_page || out_page->size < sizeof(falcon_rb_list_page) ||
        request->max_entries == 0) {
        return FALCON_RB_ERR_INVALID_ARGUMENT;
    }
    if (!b->connected) return FALCON_RB_ERR_INVALID_STATE;
    if (request->generation <= b->cancelled_generation) {
        return FALCON_RB_ERR_CANCELLED;
    }
    if (request->max_entries > b->config.max_page_entries) {
        b->stats.error_count++;
        emit(b, FALCON_RB_EVENT_ERROR, request->generation, 0,
             FALCON_RB_ERR_PAGE_LIMIT_EXCEEDED);
        return FALCON_RB_ERR_PAGE_LIMIT_EXCEEDED;
    }
    const int32_t secret_rc = check_secret(b, request->generation);
    if (secret_rc != FALCON_RB_OK) {
        b->stats.error_count++;
        return secret_rc;
    }
    const uint32_t start = parse_index(request->page_token);
    if (start > ENTRY_COUNT) {
        b->stats.error_count++;
        emit(b, FALCON_RB_EVENT_ERROR, request->generation, 0,
             FALCON_RB_ERR_INVALID_ARGUMENT);
        return FALCON_RB_ERR_INVALID_ARGUMENT;
    }
    const uint32_t available = ENTRY_COUNT - start;
    const uint32_t count = request->max_entries < available
                               ? request->max_entries : available;
    falcon_rb_entry* entries = (falcon_rb_entry*)calloc(
        count ? count : 1u, sizeof(falcon_rb_entry));
    if (!entries) return FALCON_RB_ERR_IO;
    if (!request->include_metadata) {
        for (uint32_t i = 0; i < count; ++i) {
            entries[i] = kEntries[start + i];
            entries[i].metadata_count = 0;
            entries[i].metadata = NULL;
        }
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            entries[i] = kEntries[start + i];
        }
    }
    static const falcon_rb_bytes kTokens[] = {
        B("0"), B("1"), B("2"), B("")
    };
    out_page->entry_count = count;
    out_page->entries = entries;
    out_page->next_page_token = kTokens[start + count];
    out_page->truncated = (start + count) < ENTRY_COUNT ? 1u : 0u;
    out_page->status_code = FALCON_RB_OK;
    b->stats.list_calls++;
    b->stats.entries_returned += count;
    emit(b, FALCON_RB_EVENT_PAGE, request->generation, count, FALCON_RB_OK);
    return FALCON_RB_OK;
}

static int32_t FALCON_RB_CALL stat(falcon_rb_browser* browser,
                                   const falcon_rb_stat_request* request,
                                   falcon_rb_entry* out_entry) {
    mem_browser* b = (mem_browser*)browser;
    if (!b || !request || request->size < sizeof(falcon_rb_stat_request) ||
        !out_entry || out_entry->size < sizeof(falcon_rb_entry) ||
        !request->path.data) {
        return FALCON_RB_ERR_INVALID_ARGUMENT;
    }
    if (!b->connected) return FALCON_RB_ERR_INVALID_STATE;
    if (request->generation <= b->cancelled_generation) {
        return FALCON_RB_ERR_CANCELLED;
    }
    const int32_t secret_rc = check_secret(b, request->generation);
    if (secret_rc != FALCON_RB_OK) {
        b->stats.error_count++;
        return secret_rc;
    }
    for (uint32_t i = 0; i < ENTRY_COUNT; ++i) {
        if (kEntries[i].path.size == request->path.size &&
            memcmp(kEntries[i].path.data, request->path.data,
                   request->path.size) == 0) {
            *out_entry = kEntries[i];
            b->stats.stat_calls++;
            return FALCON_RB_OK;
        }
    }
    b->stats.error_count++;
    emit(b, FALCON_RB_EVENT_ERROR, request->generation, 0, FALCON_RB_ERR_IO);
    return FALCON_RB_ERR_IO;
}

static int32_t FALCON_RB_CALL cancel(falcon_rb_browser* browser,
                                     uint64_t generation) {
    mem_browser* b = (mem_browser*)browser;
    if (!b) return FALCON_RB_ERR_INVALID_ARGUMENT;
    if (generation > b->cancelled_generation) {
        b->cancelled_generation = generation;
        b->stats.cancel_count++;
        emit(b, FALCON_RB_EVENT_CANCELLED, generation, 0, FALCON_RB_OK);
    }
    return FALCON_RB_OK;
}

static int32_t FALCON_RB_CALL statistics(falcon_rb_browser* browser,
                                         falcon_rb_browser_stats* out_stats) {
    mem_browser* b = (mem_browser*)browser;
    if (!b || !out_stats ||
        out_stats->size < sizeof(falcon_rb_browser_stats)) {
        return FALCON_RB_ERR_INVALID_ARGUMENT;
    }
    *out_stats = b->stats;
    return FALCON_RB_OK;
}

static void FALCON_RB_CALL destroy_browser(falcon_rb_browser* browser) {
    mem_browser* b = (mem_browser*)browser;
    if (!b) return;
    emit(b, FALCON_RB_EVENT_COMPLETED, b->cancelled_generation, 0,
         FALCON_RB_OK);
    free(b);
}

static void FALCON_RB_CALL provider_free(void* ptr) { free(ptr); }

static void FALCON_RB_CALL shutdown(void) {}

static const falcon_rb_provider_v1 kProvider = {
    sizeof(falcon_rb_provider_v1),
    FALCON_RB_ABI_VERSION,
    FALCON_RB_CAP_PAGINATION | FALCON_RB_CAP_METADATA |
        FALCON_RB_CAP_SECRETS | FALCON_RB_CAP_HOST_NETWORK |
        FALCON_RB_CAP_CANCEL,
    create_browser,
    connect,
    list,
    stat,
    cancel,
    statistics,
    destroy_browser,
    provider_free,
    shutdown,
};

FALCON_RB_API int32_t FALCON_RB_CALL falcon_rb_query(
    uint32_t abi_version,
    const falcon_rb_host_api* host,
    const falcon_rb_provider_v1** out_provider) {
    (void)host;
    if (!out_provider) return FALCON_RB_ERR_INVALID_ARGUMENT;
    *out_provider = NULL;
    if (!FALCON_RB_ABI_COMPATIBLE(abi_version)) {
        return FALCON_RB_ERR_INCOMPATIBLE_ABI;
    }
    *out_provider = &kProvider;
    return FALCON_RB_OK;
}
