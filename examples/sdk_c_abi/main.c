/* MOB-006: pure C11 consumer of the versioned Falcon Download SDK C ABI.
 *
 * Builds with -std=c11 -pedantic-errors (or /std:c11), links Falcon::download
 * and never includes a C++ header. Two modes:
 *   no args                      -> offline ABI / struct-size / UTF-8 / control checks
 *   <url1> <out_dir> <url2>      -> real download + callback + unregister proof
 */
#include <falcon/abi/sdk_abi.h>

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct counters {
    int status_events;
    int error_events;
    uint64_t last_task_id;
    int32_t last_status;
} counters;

static void FALCON_SDK_CALL on_status(uint64_t task_id, int32_t old_status,
                                      int32_t new_status, void* user_data) {
    counters* c = (counters*)user_data;
    (void)old_status;
    c->status_events += 1;
    c->last_task_id = task_id;
    c->last_status = new_status;
}

static void FALCON_SDK_CALL on_error(uint64_t task_id, const falcon_sdk_str* message,
                                     void* user_data) {
    counters* c = (counters*)user_data;
    (void)task_id;
    (void)message;
    c->error_events += 1;
}

static falcon_sdk_str cstr(const char* text) {
    falcon_sdk_str view;
    view.data = text;
    view.size = (uint32_t)strlen(text);
    return view;
}

#define CHECK(cond, label)                                                    \
    do {                                                                      \
        if (!(cond)) {                                                        \
            fprintf(stderr, "MOB-006 FAILED at %s (line %d)\n", label, __LINE__); \
            return 1;                                                         \
        }                                                                     \
    } while (0)

/* Legacy v1-only caller layout: no generation/revision tail fields. */
typedef struct legacy_snapshot_v1 {
    uint32_t size;
    uint64_t task_id;
    int32_t status;
    int32_t priority;
    uint64_t downloaded_bytes;
    uint64_t total_bytes;
    uint64_t speed;
    float progress;
    falcon_sdk_str url;
    falcon_sdk_str output_path;
    falcon_sdk_str error_message;
} legacy_snapshot_v1;

static int offline_checks(void) {
    int32_t err = FALCON_SDK_OK;
    CHECK(falcon_sdk_abi_version() == FALCON_SDK_ABI_VERSION, "abi_version");
    CHECK(falcon_sdk_abi_compatible(FALCON_SDK_ABI_VERSION) == FALCON_SDK_OK, "abi_compatible");
    CHECK(falcon_sdk_abi_compatible(0u) == FALCON_SDK_ERR_INCOMPATIBLE_ABI, "abi_incompatible");
    CHECK(strcmp(falcon_sdk_error_string(FALCON_SDK_ERR_NOT_FOUND), "not_found") == 0,
          "error_string");

    falcon_sdk_str_array protocols;
    memset(&protocols, 0, sizeof(protocols));

    {
        falcon_sdk_engine_options small;
        memset(&small, 0, sizeof(small));
        small.size = 4u;
        CHECK(falcon_sdk_engine_create(&small, &err) == NULL &&
                  err == FALCON_SDK_ERR_STRUCT_TOO_SMALL,
              "engine_options_too_small");
    }
    {
        falcon_sdk_engine_options bad_version;
        memset(&bad_version, 0, sizeof(bad_version));
        bad_version.size = sizeof(bad_version);
        bad_version.abi_version = 0xFFFF0000u;
        CHECK(falcon_sdk_engine_create(&bad_version, &err) == NULL &&
                  err == FALCON_SDK_ERR_INCOMPATIBLE_ABI,
              "engine_options_bad_abi");
    }

    falcon_sdk_engine_options options;
    memset(&options, 0, sizeof(options));
    options.size = sizeof(options);
    options.abi_version = FALCON_SDK_ABI_VERSION;
    options.max_concurrent_tasks = 2u;
    falcon_sdk_engine* engine = falcon_sdk_engine_create(&options, &err);
    CHECK(engine != NULL && err == FALCON_SDK_OK, "engine_create");

    CHECK(falcon_sdk_engine_supported_protocols(engine, &protocols) == FALCON_SDK_OK,
          "supported_protocols");
    CHECK(protocols.count > 0u && protocols.items != NULL, "protocols_nonempty");
    int http_found = 0;
    for (uint32_t i = 0; i < protocols.count; ++i) {
        if (protocols.items[i].size == 4u &&
            memcmp(protocols.items[i].data, "http", 4u) == 0) {
            http_found = 1;
        }
    }
    falcon_sdk_string_array_free(protocols);
    CHECK(http_found, "http_protocol");

    uint64_t task_id = 0;
    const falcon_sdk_str bad_scheme = cstr("unknown-scheme://example.invalid/file.bin");
    CHECK(falcon_sdk_engine_add_task(engine, &bad_scheme, NULL, &task_id) ==
              FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL,
          "unsupported_protocol");

    /* Invalid UTF-8 byte sequence (0xFF) must never reach C++ unvalidated. */
    const unsigned char invalid_utf8[] = {'h', 't', 't', 'p', ':', '/', '/', 0xFFu, 0};
    falcon_sdk_str bad_utf8 = {(const char*)invalid_utf8, 8u};
    CHECK(falcon_sdk_engine_add_task(engine, &bad_utf8, NULL, &task_id) ==
              FALCON_SDK_ERR_INVALID_ARGUMENT,
          "invalid_utf8");

    falcon_sdk_task_options task_options;
    memset(&task_options, 0, sizeof(task_options));
    task_options.size = 3u;
    const falcon_sdk_str task_url = cstr("http://127.0.0.1:1/mob006.bin");
    CHECK(falcon_sdk_engine_add_task(engine, &task_url, &task_options, &task_id) ==
              FALCON_SDK_ERR_STRUCT_TOO_SMALL,
          "task_options_too_small");

    task_options.size = sizeof(task_options);
    task_options.output_directory = cstr(".");
    task_options.output_filename = cstr("mob006-offline.bin");
    const falcon_sdk_str offline_url = cstr("http://127.0.0.1:1/mob006.bin");
    CHECK(falcon_sdk_engine_add_task(engine, &offline_url, &task_options, &task_id) ==
              FALCON_SDK_OK && task_id != 0u,
          "add_task");

    legacy_snapshot_v1 legacy;
    memset(&legacy, 0, sizeof(legacy));
    legacy.size = sizeof(legacy);
    CHECK(legacy.size == FALCON_SDK_TASK_SNAPSHOT_V1_SIZE, "v1_size_macro");
    _Alignas(falcon_sdk_task_snapshot) unsigned char legacy_buf[sizeof(legacy_snapshot_v1)];
    memcpy(legacy_buf, &legacy, sizeof(legacy));
    CHECK(falcon_sdk_engine_snapshot(engine, task_id,
                                     (falcon_sdk_task_snapshot*)legacy_buf) == FALCON_SDK_OK,
          "legacy_snapshot");
    memcpy(&legacy, legacy_buf, sizeof(legacy));
    CHECK(legacy.task_id == task_id && legacy.status == FALCON_SDK_STATUS_PENDING,
          "legacy_snapshot_pending");
    CHECK(legacy.url.size > 0u && legacy.url.data != NULL, "legacy_snapshot_url");
    falcon_sdk_string_free(legacy.url);
    falcon_sdk_string_free(legacy.output_path);
    falcon_sdk_string_free(legacy.error_message);

    falcon_sdk_task_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.size = sizeof(snap);
    CHECK(falcon_sdk_engine_snapshot(engine, task_id, &snap) == FALCON_SDK_OK &&
              snap.size == sizeof(snap),
          "full_snapshot");
    CHECK(snap.status == FALCON_SDK_STATUS_PENDING &&
              snap.priority == FALCON_SDK_PRIORITY_NORMAL,
          "snapshot_fields");
    falcon_sdk_string_free(snap.url);
    falcon_sdk_string_free(snap.output_path);
    falcon_sdk_string_free(snap.error_message);

    uint32_t count = 0;
    CHECK(falcon_sdk_engine_snapshot_count(engine, &count) == FALCON_SDK_OK && count == 1u,
          "snapshot_count");
    falcon_sdk_snapshot_array all;
    memset(&all, 0, sizeof(all));
    all.item_size = sizeof(falcon_sdk_task_snapshot);
    CHECK(falcon_sdk_engine_snapshots(engine, &all) == FALCON_SDK_OK && all.count == 1u,
          "snapshots");
    CHECK(all.items[0].task_id == task_id, "snapshots_id");
    falcon_sdk_snapshot_array_free(all);

    CHECK(falcon_sdk_engine_adjust_task_priority(engine, task_id,
                                                 FALCON_SDK_PRIORITY_HIGH) == FALCON_SDK_OK,
          "adjust_priority");
    snap.size = sizeof(snap);
    CHECK(falcon_sdk_engine_snapshot(engine, task_id, &snap) == FALCON_SDK_OK &&
              snap.priority == FALCON_SDK_PRIORITY_HIGH,
          "priority_updated");
    falcon_sdk_string_free(snap.url);
    falcon_sdk_string_free(snap.output_path);
    falcon_sdk_string_free(snap.error_message);

    counters c;
    memset(&c, 0, sizeof(c));
    falcon_sdk_callbacks callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.size = sizeof(callbacks);
    callbacks.on_status = on_status;
    callbacks.on_error = on_error;
    callbacks.user_data = &c;
    int32_t cb_err = FALCON_SDK_OK;
    falcon_sdk_listener* listener =
        falcon_sdk_engine_register_callbacks(engine, &callbacks, &cb_err);
    CHECK(listener != NULL && cb_err == FALCON_SDK_OK, "register_callbacks");

    CHECK(falcon_sdk_engine_discard_unstarted_task(engine, task_id) == FALCON_SDK_OK,
          "discard_unstarted_task");
    CHECK(c.status_events == 0, "discard_emits_no_status_event");
    falcon_sdk_engine_unregister_callbacks(engine, listener);

    uint32_t remaining = 99u;
    CHECK(falcon_sdk_engine_drain_for_shutdown(engine, 100u, &remaining) == FALCON_SDK_OK &&
              remaining == 0u,
          "drain_for_shutdown");

    falcon_sdk_engine_destroy(engine);
    printf("MOB-006 C ABI offline OK\n");
    return 0;
}

static int run_download_checks(const char* url1, const char* out_dir, const char* url2) {
    int32_t err = FALCON_SDK_OK;
    falcon_sdk_engine* engine = falcon_sdk_engine_create(NULL, &err);
    CHECK(engine != NULL && err == FALCON_SDK_OK, "engine_create_default");

    counters c;
    memset(&c, 0, sizeof(c));
    falcon_sdk_callbacks callbacks;
    memset(&callbacks, 0, sizeof(callbacks));
    callbacks.size = sizeof(callbacks);
    callbacks.on_status = on_status;
    callbacks.on_error = on_error;
    callbacks.user_data = &c;
    falcon_sdk_listener* listener =
        falcon_sdk_engine_register_callbacks(engine, &callbacks, &err);
    CHECK(listener != NULL && err == FALCON_SDK_OK, "register_callbacks");

    falcon_sdk_task_options opts;
    memset(&opts, 0, sizeof(opts));
    opts.size = sizeof(opts);
    opts.output_directory = cstr(out_dir);
    opts.output_filename = cstr("mob006-first.bin");
    opts.overwrite_existing = 1u;

    const falcon_sdk_str first_url = cstr(url1);
    const falcon_sdk_str second_url = cstr(url2);
    uint64_t task1 = 0;
    const int32_t add_rc = falcon_sdk_engine_add_task(engine, &first_url, &opts, &task1);
    if (add_rc != FALCON_SDK_OK) {
        fprintf(stderr, "add_task_1 failed rc=%d (%s) url=%s out=%s\n",
                (int)add_rc, falcon_sdk_error_string(add_rc), url1, out_dir);
        return 1;
    }
    CHECK(falcon_sdk_engine_start_task(engine, task1) == FALCON_SDK_OK, "start_task_1");
    CHECK(falcon_sdk_engine_wait_all(engine) == FALCON_SDK_OK, "wait_all_1");

    falcon_sdk_task_snapshot snap;
    memset(&snap, 0, sizeof(snap));
    snap.size = sizeof(snap);
    CHECK(falcon_sdk_engine_snapshot(engine, task1, &snap) == FALCON_SDK_OK, "snapshot_1");
    CHECK(snap.status == FALCON_SDK_STATUS_COMPLETED, "completed_1");
    CHECK(snap.total_bytes > 0u && snap.downloaded_bytes == snap.total_bytes, "bytes_1");
    CHECK(c.status_events > 0 && c.last_status == FALCON_SDK_STATUS_COMPLETED,
          "callback_status");
    printf("MOB-006 output=%.*s\n", (int)snap.output_path.size, snap.output_path.data);
    falcon_sdk_string_free(snap.url);
    falcon_sdk_string_free(snap.output_path);
    falcon_sdk_string_free(snap.error_message);

    /* Deregistration rule: after this returns, zero callbacks may fire. */
    falcon_sdk_engine_unregister_callbacks(engine, listener);
    const int events_after_unregister = c.status_events + c.error_events;

    opts.output_filename = cstr("mob006-second.bin");
    opts.overwrite_existing = 1u;
    uint64_t task2 = 0;
    CHECK(falcon_sdk_engine_add_task(engine, &second_url, &opts, &task2) == FALCON_SDK_OK,
          "add_task_2");
    CHECK(falcon_sdk_engine_start_task(engine, task2) == FALCON_SDK_OK, "start_task_2");
    CHECK(falcon_sdk_engine_wait_all(engine) == FALCON_SDK_OK, "wait_all_2");

    memset(&snap, 0, sizeof(snap));
    snap.size = sizeof(snap);
    CHECK(falcon_sdk_engine_snapshot(engine, task2, &snap) == FALCON_SDK_OK &&
              snap.status == FALCON_SDK_STATUS_COMPLETED,
          "completed_2");
    CHECK(c.status_events + c.error_events == events_after_unregister,
          "no_callbacks_after_unregister");
    falcon_sdk_string_free(snap.url);
    falcon_sdk_string_free(snap.output_path);
    falcon_sdk_string_free(snap.error_message);

    falcon_sdk_engine_destroy(engine);
    printf("MOB-006 C ABI download OK; status_events=%d\n", events_after_unregister);
    return 0;
}

int main(int argc, char** argv) {
    if (argc == 1) return offline_checks();
    if (argc == 4) return run_download_checks(argv[1], argv[2], argv[3]);
    fprintf(stderr, "usage: sdk_c_abi_example [url1 out_dir url2]\n");
    return 2;
}
