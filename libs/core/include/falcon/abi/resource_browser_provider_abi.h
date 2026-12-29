/**
 * @file resource_browser_provider_abi.h
 * @brief PLUGCAT-008 versioned C11 ABI for dynamic storage/resource-browser providers
 *
 * Pure C11 binary contract, independent of the C++ IResourceBrowser interface.
 * Providers never receive raw credentials or direct socket capabilities:
 * secrets and HTTP GET are brokered by the host API. See
 * docs/design/storage-provider-abi-rfc.zh.md for lifecycle, thread, pagination,
 * cancellation and crash-boundary rules.
 */
#ifndef FALCON_RESOURCE_BROWSER_PROVIDER_ABI_H
#define FALCON_RESOURCE_BROWSER_PROVIDER_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && !defined(__GNUC__)
#  define FALCON_RB_CALL __cdecl
#else
#  define FALCON_RB_CALL
#endif

#if defined(_WIN32) && defined(FALCON_RB_SHARED)
#  if defined(FALCON_RB_BUILDING)
#    define FALCON_RB_API __declspec(dllexport)
#  else
#    define FALCON_RB_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define FALCON_RB_API __attribute__((visibility("default")))
#else
#  define FALCON_RB_API
#endif

#define FALCON_RB_ABI_MAJOR 1u
#define FALCON_RB_ABI_MINOR 0u
#define FALCON_RB_ABI_VERSION \
    ((uint32_t)((FALCON_RB_ABI_MAJOR << 16) | FALCON_RB_ABI_MINOR))
#define FALCON_RB_ABI_COMPATIBLE(v) \
    (((uint32_t)(v) >> 16) == FALCON_RB_ABI_MAJOR)

#define FALCON_RB_OK                       0
#define FALCON_RB_ERR_INVALID_ARGUMENT    -1
#define FALCON_RB_ERR_INCOMPATIBLE_ABI    -2
#define FALCON_RB_ERR_STRUCT_TOO_SMALL    -3
#define FALCON_RB_ERR_INVALID_STATE       -4
#define FALCON_RB_ERR_AUTH_REJECTED       -5
#define FALCON_RB_ERR_SECRET_EXPIRED      -6
#define FALCON_RB_ERR_CANCELLED           -7
#define FALCON_RB_ERR_PAGE_LIMIT_EXCEEDED -8
#define FALCON_RB_ERR_UNSUPPORTED_SCHEME  -9
#define FALCON_RB_ERR_IO                 -10
#define FALCON_RB_ERR_TIMEOUT            -11

#define FALCON_RB_CAP_PAGINATION       0x00000001u
#define FALCON_RB_CAP_METADATA         0x00000002u
#define FALCON_RB_CAP_SECRETS          0x00000004u
#define FALCON_RB_CAP_HOST_NETWORK     0x00000008u
#define FALCON_RB_CAP_CANCEL           0x00000010u

#define FALCON_RB_TYPE_UNKNOWN         0u
#define FALCON_RB_TYPE_FILE            1u
#define FALCON_RB_TYPE_DIRECTORY       2u
#define FALCON_RB_TYPE_SYMLINK         3u

#define FALCON_RB_EVENT_STARTED        1
#define FALCON_RB_EVENT_PAGE           2
#define FALCON_RB_EVENT_CANCELLED      3
#define FALCON_RB_EVENT_ERROR          4
#define FALCON_RB_EVENT_COMPLETED      5

typedef struct falcon_rb_bytes {
    const char* data;
    uint32_t size;
} falcon_rb_bytes;

typedef struct falcon_rb_secret_view {
    const uint8_t* data;
    uint32_t size;
} falcon_rb_secret_view;

typedef struct falcon_rb_pair {
    falcon_rb_bytes key;
    falcon_rb_bytes value;
} falcon_rb_pair;

typedef struct falcon_rb_http_response {
    uint32_t size;
    int32_t status_code;
    falcon_rb_bytes body;
} falcon_rb_http_response;

typedef struct falcon_rb_host_api {
    uint32_t size;
    uint32_t abi_version;
    void (FALCON_RB_CALL *host_free)(void* ptr);
    int32_t (FALCON_RB_CALL *secret_acquire)(
        void* secret_handle, falcon_rb_secret_view* out);
    void (FALCON_RB_CALL *secret_release)(
        void* secret_handle, const falcon_rb_secret_view* view);
    int32_t (FALCON_RB_CALL *network_get)(
        void* network_handle, const falcon_rb_bytes* url,
        const falcon_rb_bytes* authorization_header,
        uint32_t timeout_ms, falcon_rb_http_response* out_response);
    void (FALCON_RB_CALL *network_release)(
        void* network_handle, falcon_rb_http_response* response);
} falcon_rb_host_api;

typedef struct falcon_rb_event {
    uint32_t size;
    int32_t kind;
    uint64_t generation;
    uint32_t entry_count;
    int32_t status_code;
} falcon_rb_event;

typedef void (FALCON_RB_CALL *falcon_rb_event_callback)(
    const falcon_rb_event* event, void* user_data);

typedef struct falcon_rb_callbacks {
    uint32_t size;
    falcon_rb_event_callback on_event;
    void* user_data;
} falcon_rb_callbacks;

typedef void falcon_rb_browser;

typedef struct falcon_rb_browser_config {
    uint32_t size;
    falcon_rb_bytes url;
    void* secret_handle;
    void* network_handle;
    const falcon_rb_host_api* host;
    uint32_t max_page_entries;
    uint32_t timeout_ms;
} falcon_rb_browser_config;

typedef struct falcon_rb_list_request {
    uint32_t size;
    falcon_rb_bytes path;
    falcon_rb_bytes page_token;
    uint32_t max_entries;
    uint64_t generation;
    uint32_t include_metadata;
} falcon_rb_list_request;

typedef struct falcon_rb_entry {
    uint32_t size;
    falcon_rb_bytes name;
    falcon_rb_bytes path;
    uint32_t resource_type;
    uint64_t content_size_bytes;
    uint64_t modified_epoch;
    falcon_rb_bytes etag;
    falcon_rb_bytes mime_type;
    uint32_t metadata_count;
    const falcon_rb_pair* metadata;
} falcon_rb_entry;

/* out_page->entries is provider-allocated and MUST be released with
 * provider->provider_free(); string views and metadata point into provider
 * storage valid until the next call on the same browser or destroy_browser(). */
typedef struct falcon_rb_list_page {
    uint32_t size;
    uint32_t entry_count;
    const falcon_rb_entry* entries;
    falcon_rb_bytes next_page_token;
    uint32_t truncated;
    int32_t status_code;
} falcon_rb_list_page;

typedef struct falcon_rb_stat_request {
    uint32_t size;
    falcon_rb_bytes path;
    uint64_t generation;
} falcon_rb_stat_request;

typedef struct falcon_rb_browser_stats {
    uint32_t size;
    uint32_t list_calls;
    uint32_t stat_calls;
    uint32_t entries_returned;
    uint32_t cancel_count;
    uint32_t error_count;
} falcon_rb_browser_stats;

typedef struct falcon_rb_provider_v1 {
    uint32_t size;
    uint32_t abi_version;
    uint32_t capabilities;
    int32_t (FALCON_RB_CALL *create_browser)(
        const falcon_rb_browser_config* config,
        falcon_rb_callbacks callbacks,
        void* user_data,
        falcon_rb_browser** out_browser);
    int32_t (FALCON_RB_CALL *connect)(falcon_rb_browser* browser);
    int32_t (FALCON_RB_CALL *list)(falcon_rb_browser* browser,
                                   const falcon_rb_list_request* request,
                                   falcon_rb_list_page* out_page);
    int32_t (FALCON_RB_CALL *stat)(falcon_rb_browser* browser,
                                   const falcon_rb_stat_request* request,
                                   falcon_rb_entry* out_entry);
    int32_t (FALCON_RB_CALL *cancel)(falcon_rb_browser* browser,
                                     uint64_t generation);
    int32_t (FALCON_RB_CALL *statistics)(falcon_rb_browser* browser,
                                         falcon_rb_browser_stats* out_stats);
    void (FALCON_RB_CALL *destroy_browser)(falcon_rb_browser* browser);
    void (FALCON_RB_CALL *provider_free)(void* ptr);
    void (FALCON_RB_CALL *shutdown)(void);
} falcon_rb_provider_v1;

typedef int32_t (FALCON_RB_CALL *falcon_rb_query_fn)(
    uint32_t abi_version,
    const falcon_rb_host_api* host,
    const falcon_rb_provider_v1** out_provider);

#ifdef __cplusplus
}
#endif

#endif /* FALCON_RESOURCE_BROWSER_PROVIDER_ABI_H */
