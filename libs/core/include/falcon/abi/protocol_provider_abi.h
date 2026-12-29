/**
 * @file protocol_provider_abi.h
 * @brief PLUGCAT-007 versioned C11 ABI for dynamic transfer protocol providers
 *
 * Pure C11 binary contract, independent of C++ TransferSession and Qt/daemon.
 * See docs/design/protocol-provider-abi-rfc.zh.md for lifecycle, thread,
 * credential, budget and crash-boundary rules. Protocol providers must pass
 * ABI and security review before entering a downloadable catalog.
 */
#ifndef FALCON_PROTOCOL_PROVIDER_ABI_H
#define FALCON_PROTOCOL_PROVIDER_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && !defined(__GNUC__)
#  define FALCON_PP_CALL __cdecl
#else
#  define FALCON_PP_CALL
#endif

#if defined(_WIN32) && defined(FALCON_PP_SHARED)
#  if defined(FALCON_PP_BUILDING)
#    define FALCON_PP_API __declspec(dllexport)
#  else
#    define FALCON_PP_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define FALCON_PP_API __attribute__((visibility("default")))
#else
#  define FALCON_PP_API
#endif

#define FALCON_PP_ABI_MAJOR 1u
#define FALCON_PP_ABI_MINOR 0u
#define FALCON_PP_ABI_VERSION \
    ((uint32_t)((FALCON_PP_ABI_MAJOR << 16) | FALCON_PP_ABI_MINOR))
#define FALCON_PP_ABI_COMPATIBLE(v) \
    (((uint32_t)(v) >> 16) == FALCON_PP_ABI_MAJOR)

#define FALCON_PP_OK                          0
#define FALCON_PP_ERR_INVALID_ARGUMENT       -1
#define FALCON_PP_ERR_INCOMPATIBLE_ABI       -2
#define FALCON_PP_ERR_STRUCT_TOO_SMALL       -3
#define FALCON_PP_ERR_INVALID_STATE          -4
#define FALCON_PP_ERR_BUDGET_EXCEEDED        -5
#define FALCON_PP_ERR_CREDENTIALS_EXPIRED    -6
#define FALCON_PP_ERR_UNSUPPORTED_PROTOCOL   -7
#define FALCON_PP_ERR_CANCELLED              -8
#define FALCON_PP_ERR_IO                     -9

#define FALCON_PP_CAP_RANDOM_ACCESS          0x00000001u
#define FALCON_PP_CAP_CREDENTIALS            0x00000002u
#define FALCON_PP_CAP_RANGE_REQUEST          0x00000004u
#define FALCON_PP_CAP_EVENT_CALLBACKS        0x00000008u

typedef struct falcon_pp_bytes {
    const char* data;
    uint32_t size;
} falcon_pp_bytes;

typedef struct falcon_pp_credential_view {
    const uint8_t* data;
    uint32_t size;
} falcon_pp_credential_view;

typedef struct falcon_pp_host_api {
    uint32_t size;
    uint32_t abi_version;
    void (FALCON_PP_CALL *host_free)(void* ptr);
    int32_t (FALCON_PP_CALL *credentials_acquire)(
        void* credentials_handle, falcon_pp_credential_view* out);
    void (FALCON_PP_CALL *credentials_release)(
        void* credentials_handle, const falcon_pp_credential_view* view);
} falcon_pp_host_api;

typedef enum falcon_pp_event_kind {
    FALCON_PP_EVENT_STARTED = 1,
    FALCON_PP_EVENT_PROGRESS = 2,
    FALCON_PP_EVENT_COMPLETED = 3,
    FALCON_PP_EVENT_CANCELLED = 4,
    FALCON_PP_EVENT_ERROR = 5
} falcon_pp_event_kind;

typedef struct falcon_pp_event {
    uint32_t size;
    falcon_pp_event_kind kind;
    uint64_t generation;
    uint64_t bytes_transferred;
    int32_t status_code;
} falcon_pp_event;

typedef void (FALCON_PP_CALL *falcon_pp_event_callback)(
    const falcon_pp_event* event, void* user_data);

typedef struct falcon_pp_callbacks {
    uint32_t size;
    falcon_pp_event_callback on_event;
    void* user_data;
} falcon_pp_callbacks;

typedef void falcon_pp_session;

typedef struct falcon_pp_session_config {
    uint32_t size;
    falcon_pp_bytes url;
    uint64_t stream_budget_bytes;
    uint64_t output_budget_bytes;
    uint32_t max_concurrency;
    uint64_t deadline_ms;
    void* credentials_handle;
    const falcon_pp_host_api* host;
} falcon_pp_session_config;

typedef struct falcon_pp_read_request {
    uint32_t size;
    uint64_t offset;
    uint32_t max_bytes;
    uint64_t generation;
    uint64_t expected_version;
} falcon_pp_read_request;

typedef struct falcon_pp_session_stats {
    uint32_t size;
    uint64_t bytes_read;
    uint64_t upstream_requests;
    uint32_t cancel_count;
    uint32_t error_count;
} falcon_pp_session_stats;

typedef struct falcon_pp_provider_v1 {
    uint32_t size;
    uint32_t abi_version;
    uint32_t capabilities;
    int32_t (FALCON_PP_CALL *create_session)(
        const falcon_pp_session_config* config,
        falcon_pp_callbacks callbacks,
        void* user_data,
        falcon_pp_session** out_session);
    int32_t (FALCON_PP_CALL *start)(falcon_pp_session* session);
    int32_t (FALCON_PP_CALL *read_at)(
        falcon_pp_session* session,
        const falcon_pp_read_request* request,
        void* destination, uint32_t capacity,
        uint32_t* bytes_read);
    int32_t (FALCON_PP_CALL *cancel)(falcon_pp_session* session,
                                     uint64_t generation);
    int32_t (FALCON_PP_CALL *statistics)(falcon_pp_session* session,
                                         falcon_pp_session_stats* out_stats);
    void (FALCON_PP_CALL *destroy_session)(falcon_pp_session* session);
    void (FALCON_PP_CALL *provider_free)(void* ptr);
    void (FALCON_PP_CALL *shutdown)(void);
} falcon_pp_provider_v1;

typedef int32_t (FALCON_PP_CALL *falcon_pp_query_fn)(
    uint32_t abi_version,
    const falcon_pp_host_api* host,
    const falcon_pp_provider_v1** out_provider);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_PROTOCOL_PROVIDER_ABI_H */
