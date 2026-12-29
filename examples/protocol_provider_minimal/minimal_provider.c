/**
 * @file minimal_provider.c
 * @brief PLUGCAT-007 independent third-party minimal C11 protocol provider
 *
 * Implements the mem:// protocol against falcon/abi/protocol_provider_abi.h
 * to demonstrate ABI versioning, budgets, cancellation, credentials and events
 * without linking any Falcon C++ library.
 */
#include <falcon/abi/protocol_provider_abi.h>

#include <stdlib.h>
#include <string.h>

#define MEM_PAYLOAD_SIZE 256u

typedef struct mem_session {
    falcon_pp_session_config config;
    falcon_pp_callbacks callbacks;
    char url[64];
    uint8_t payload[MEM_PAYLOAD_SIZE];
    int started;
    uint64_t cancelled_generation;
    uint64_t bytes_read;
    uint64_t upstream_requests;
    uint32_t cancel_count;
    uint32_t error_count;
} mem_session;

static void emit(const mem_session* s, falcon_pp_event_kind kind,
                 uint64_t generation, uint64_t bytes, int32_t status) {
    if (!s->callbacks.on_event) return;
    falcon_pp_event event;
    event.size = sizeof(event);
    event.kind = kind;
    event.generation = generation;
    event.bytes_transferred = bytes;
    event.status_code = status;
    s->callbacks.on_event(&event, s->callbacks.user_data);
}

static int32_t FALCON_PP_CALL create_session(
    const falcon_pp_session_config* config,
    falcon_pp_callbacks callbacks,
    void* user_data,
    falcon_pp_session** out_session) {
    if (!config || config->size < sizeof(falcon_pp_session_config) ||
        !out_session || !config->host ||
        config->host->size < sizeof(falcon_pp_host_api)) {
        return FALCON_PP_ERR_INVALID_ARGUMENT;
    }
    if (!config->url.data || config->url.size < 7 ||
        memcmp(config->url.data, "mem://", 6) != 0) {
        return FALCON_PP_ERR_UNSUPPORTED_PROTOCOL;
    }
    if (config->stream_budget_bytes == 0 || config->output_budget_bytes == 0 ||
        callbacks.size < sizeof(falcon_pp_callbacks)) {
        return FALCON_PP_ERR_INVALID_ARGUMENT;
    }
    mem_session* s = (mem_session*)calloc(1, sizeof(mem_session));
    if (!s) return FALCON_PP_ERR_IO;
    s->config = *config;
    s->callbacks = callbacks;
    s->callbacks.user_data = user_data;
    const uint32_t copy_len = config->url.size < sizeof(s->url) - 1
                                  ? config->url.size
                                  : (uint32_t)(sizeof(s->url) - 1);
    memcpy(s->url, config->url.data, copy_len);
    s->url[copy_len] = '\0';
    for (uint32_t i = 0; i < MEM_PAYLOAD_SIZE; ++i) {
        s->payload[i] = (uint8_t)((i * 31 + 7) & 0xff);
    }
    *out_session = (falcon_pp_session*)s;
    emit(s, FALCON_PP_EVENT_STARTED, 0, 0, FALCON_PP_OK);
    return FALCON_PP_OK;
}

static int32_t FALCON_PP_CALL start(falcon_pp_session* session) {
    mem_session* s = (mem_session*)session;
    if (!s) return FALCON_PP_ERR_INVALID_ARGUMENT;
    if (s->started) return FALCON_PP_ERR_INVALID_STATE;
    s->started = 1;
    emit(s, FALCON_PP_EVENT_STARTED, 1, 0, FALCON_PP_OK);
    return FALCON_PP_OK;
}

static int32_t FALCON_PP_CALL read_at(falcon_pp_session* session,
                                      const falcon_pp_read_request* request,
                                      void* destination, uint32_t capacity,
                                      uint32_t* bytes_read) {
    mem_session* s = (mem_session*)session;
    if (!s || !request || request->size < sizeof(falcon_pp_read_request) ||
        !destination || !bytes_read || request->max_bytes == 0) {
        return FALCON_PP_ERR_INVALID_ARGUMENT;
    }
    if (!s->started) return FALCON_PP_ERR_INVALID_STATE;
    if (request->generation <= s->cancelled_generation) {
        return FALCON_PP_ERR_CANCELLED;
    }
    if (s->config.credentials_handle) {
        falcon_pp_credential_view view = {NULL, 0};
        const int32_t rc = s->config.host->credentials_acquire(
            s->config.credentials_handle, &view);
        if (rc != FALCON_PP_OK || view.data == NULL || view.size == 0) {
            s->error_count++;
            emit(s, FALCON_PP_EVENT_ERROR, request->generation, 0,
                 FALCON_PP_ERR_CREDENTIALS_EXPIRED);
            return FALCON_PP_ERR_CREDENTIALS_EXPIRED;
        }
        s->config.host->credentials_release(s->config.credentials_handle, &view);
    }
    if (request->max_bytes > capacity ||
        request->max_bytes > s->config.stream_budget_bytes ||
        request->offset > MEM_PAYLOAD_SIZE ||
        request->max_bytes > MEM_PAYLOAD_SIZE - request->offset) {
        return FALCON_PP_ERR_BUDGET_EXCEEDED;
    }
    if (request->max_bytes > s->config.output_budget_bytes - s->bytes_read) {
        return FALCON_PP_ERR_BUDGET_EXCEEDED;
    }
    memcpy(destination, s->payload + request->offset, request->max_bytes);
    *bytes_read = request->max_bytes;
    s->bytes_read += request->max_bytes;
    s->upstream_requests++;
    emit(s, FALCON_PP_EVENT_PROGRESS, request->generation, s->bytes_read,
         FALCON_PP_OK);
    return FALCON_PP_OK;
}

static int32_t FALCON_PP_CALL cancel(falcon_pp_session* session,
                                     uint64_t generation) {
    mem_session* s = (mem_session*)session;
    if (!s) return FALCON_PP_ERR_INVALID_ARGUMENT;
    if (generation > s->cancelled_generation) {
        s->cancelled_generation = generation;
        s->cancel_count++;
        emit(s, FALCON_PP_EVENT_CANCELLED, generation, s->bytes_read,
             FALCON_PP_OK);
    }
    return FALCON_PP_OK;
}

static int32_t FALCON_PP_CALL statistics(falcon_pp_session* session,
                                         falcon_pp_session_stats* out_stats) {
    mem_session* s = (mem_session*)session;
    if (!s || !out_stats ||
        out_stats->size < sizeof(falcon_pp_session_stats)) {
        return FALCON_PP_ERR_INVALID_ARGUMENT;
    }
    out_stats->bytes_read = s->bytes_read;
    out_stats->upstream_requests = s->upstream_requests;
    out_stats->cancel_count = s->cancel_count;
    out_stats->error_count = s->error_count;
    return FALCON_PP_OK;
}

static void FALCON_PP_CALL destroy_session(falcon_pp_session* session) {
    mem_session* s = (mem_session*)session;
    if (!s) return;
    emit(s, FALCON_PP_EVENT_COMPLETED, s->cancelled_generation, s->bytes_read,
         FALCON_PP_OK);
    free(s);
}

static void FALCON_PP_CALL provider_free(void* ptr) {
    free(ptr);
}

static void FALCON_PP_CALL shutdown(void) {}

static const falcon_pp_provider_v1 kProvider = {
    sizeof(falcon_pp_provider_v1),
    FALCON_PP_ABI_VERSION,
    FALCON_PP_CAP_RANDOM_ACCESS | FALCON_PP_CAP_RANGE_REQUEST |
        FALCON_PP_CAP_CREDENTIALS | FALCON_PP_CAP_EVENT_CALLBACKS,
    create_session,
    start,
    read_at,
    cancel,
    statistics,
    destroy_session,
    provider_free,
    shutdown,
};

FALCON_PP_API int32_t FALCON_PP_CALL falcon_pp_query(
    uint32_t abi_version,
    const falcon_pp_host_api* host,
    const falcon_pp_provider_v1** out_provider) {
    (void)host;
    if (!out_provider) return FALCON_PP_ERR_INVALID_ARGUMENT;
    *out_provider = NULL;
    if (!FALCON_PP_ABI_COMPATIBLE(abi_version)) {
        return FALCON_PP_ERR_INCOMPATIBLE_ABI;
    }
    *out_provider = &kProvider;
    return FALCON_PP_OK;
}
