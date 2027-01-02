// MOB-006: C ABI conformance, struct-size evolution, UTF-8 validation,
// callback deregistration and C++ exception isolation tests.
#include <falcon/abi/sdk_abi.h>
#include <falcon/exceptions.hpp>

#include <gtest/gtest.h>

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>

#if FALCON_FAILURE_INJECTION
namespace falcon::detail {
void set_sdk_abi_exception_hook_for_test(void (*hook)());
}
#endif

namespace {

struct CallbackCounts {
    int status = 0;
    int error = 0;
    std::int32_t last_status = -1;
};

void FALCON_SDK_CALL on_status(std::uint64_t, std::int32_t, std::int32_t new_status,
                               void* user_data) {
    auto* counts = static_cast<CallbackCounts*>(user_data);
    ++counts->status;
    counts->last_status = new_status;
}

void FALCON_SDK_CALL on_error(std::uint64_t, const falcon_sdk_str*, void* user_data) {
    ++static_cast<CallbackCounts*>(user_data)->error;
}

// Only called with string literals (static storage duration), so the returned
// view stays valid for the whole test. Never construct a view from a temporary.
falcon_sdk_str view(const char* text) {
    return {text, static_cast<std::uint32_t>(std::strlen(text))};
}

void free_snapshot(falcon_sdk_task_snapshot& snap) {
    falcon_sdk_string_free(snap.url);
    falcon_sdk_string_free(snap.output_path);
    falcon_sdk_string_free(snap.error_message);
}

struct EngineGuard {
    falcon_sdk_engine* engine = nullptr;
    ~EngineGuard() { falcon_sdk_engine_destroy(engine); }
};

TEST(SdkCAbiTest, VersionAndErrorCodes) {
    EXPECT_EQ(falcon_sdk_abi_version(), FALCON_SDK_ABI_VERSION);
    EXPECT_EQ(FALCON_SDK_ABI_COMPATIBLE(falcon_sdk_abi_version()), 1u);
    EXPECT_EQ(FALCON_SDK_ABI_COMPATIBLE(0x00020000u), 0u);
    EXPECT_EQ(falcon_sdk_abi_compatible(FALCON_SDK_ABI_VERSION), FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_abi_compatible(0x00020000u), FALCON_SDK_ERR_INCOMPATIBLE_ABI);
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_OK), "ok");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_INCOMPATIBLE_ABI), "incompatible_abi");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_STRUCT_TOO_SMALL), "struct_too_small");
    EXPECT_STREQ(falcon_sdk_error_string(9999), "unknown_error");
}

TEST(SdkCAbiTest, StructSizeEvolutionBothDirections) {
    std::int32_t err = FALCON_SDK_OK;

    // Old caller struct smaller than V1 minimum -> explicitly rejected.
    falcon_sdk_engine_options tiny{};
    tiny.size = 4;
    EXPECT_EQ(falcon_sdk_engine_create(&tiny, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_ERR_STRUCT_TOO_SMALL);

    // Incompatible major version -> rejected.
    falcon_sdk_engine_options wrong_version{};
    wrong_version.size = sizeof(wrong_version);
    wrong_version.abi_version = 0x00020000u;
    EXPECT_EQ(falcon_sdk_engine_create(&wrong_version, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_ERR_INCOMPATIBLE_ABI);

    // Future caller struct with extra tail bytes -> accepted, known fields honored.
    struct FutureEngineOptions {
        falcon_sdk_engine_options v1;
        std::uint64_t future_field;
    } future{};
    future.v1.size = sizeof(future);
    future.v1.abi_version = FALCON_SDK_ABI_VERSION;
    future.v1.max_concurrent_tasks = 3;
    future.future_field = 0xDEADBEEFu;
    EngineGuard guard{falcon_sdk_engine_create(&future.v1, &err)};
    ASSERT_NE(guard.engine, nullptr);
    EXPECT_EQ(err, FALCON_SDK_OK);
    EXPECT_EQ(future.future_field, 0xDEADBEEFu); // library never writes past its known size

    falcon_sdk_str_array protocols{};
    EXPECT_EQ(falcon_sdk_engine_supported_protocols(guard.engine, &protocols), FALCON_SDK_OK);
    ASSERT_GT(protocols.count, 0u);
    falcon_sdk_string_array_free(protocols);

    // Legacy V1 caller snapshot (smaller than current struct) -> OK, reports written size.
    struct LegacySnapshot {
        std::uint32_t size;
        std::uint64_t task_id;
        std::int32_t status;
        std::int32_t priority;
        std::uint64_t downloaded_bytes;
        std::uint64_t total_bytes;
        std::uint64_t speed;
        float progress;
        falcon_sdk_str url;
        falcon_sdk_str output_path;
        falcon_sdk_str error_message;
    } legacy{};
    static_assert(sizeof(LegacySnapshot) == FALCON_SDK_TASK_SNAPSHOT_V1_SIZE,
                  "v1 snapshot size contract");
    legacy.size = sizeof(legacy);

    falcon_sdk_task_options small_opts{};
    small_opts.size = 4;
    const falcon_sdk_str url = view("http://127.0.0.1:1/mob006.bin");
    std::uint64_t task_id = 0;
    EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, &url, &small_opts, &task_id),
              FALCON_SDK_ERR_STRUCT_TOO_SMALL);
    falcon_sdk_task_options opts{};
    opts.size = sizeof(opts);
    opts.output_directory = view(".");
    opts.output_filename = view("mob006-c-abi-test.bin");
    ASSERT_EQ(falcon_sdk_engine_add_task(guard.engine, &url, &opts, &task_id),
              FALCON_SDK_OK);
    ASSERT_NE(task_id, 0u);

    EXPECT_EQ(falcon_sdk_engine_snapshot(guard.engine, task_id,
              reinterpret_cast<falcon_sdk_task_snapshot*>(&legacy)), FALCON_SDK_OK);
    EXPECT_EQ(legacy.size, sizeof(LegacySnapshot));
    EXPECT_EQ(legacy.task_id, task_id);
    EXPECT_EQ(legacy.status, FALCON_SDK_STATUS_PENDING);
    EXPECT_NE(legacy.url.data, nullptr);
    falcon_sdk_string_free(legacy.url);
    falcon_sdk_string_free(legacy.output_path);
    falcon_sdk_string_free(legacy.error_message);

    // Current caller snapshot -> v2 struct size is reported and fields populated.
    falcon_sdk_task_snapshot current{};
    current.size = sizeof(current);
    ASSERT_EQ(falcon_sdk_engine_snapshot(guard.engine, task_id, &current), FALCON_SDK_OK);
    EXPECT_EQ(current.size, sizeof(current));
    EXPECT_EQ(current.task_id, task_id);
    EXPECT_EQ(current.status, FALCON_SDK_STATUS_PENDING);
    free_snapshot(current);

    // Snapshot array with legacy item_size.
    falcon_sdk_snapshot_array array{};
    array.item_size = FALCON_SDK_TASK_SNAPSHOT_V1_SIZE;
    ASSERT_EQ(falcon_sdk_engine_snapshots(guard.engine, &array), FALCON_SDK_OK);
    ASSERT_EQ(array.count, 1u);
    EXPECT_EQ(array.item_size, FALCON_SDK_TASK_SNAPSHOT_V1_SIZE);
    EXPECT_EQ(array.items[0].task_id, task_id);
    falcon_sdk_string_free(array.items[0].url);
    falcon_sdk_string_free(array.items[0].output_path);
    falcon_sdk_string_free(array.items[0].error_message);
    falcon_sdk_free(array.items);

    // Reject too-small snapshot / array item size.
    falcon_sdk_task_snapshot bad{};
    bad.size = 8;
    EXPECT_EQ(falcon_sdk_engine_snapshot(guard.engine, task_id, &bad),
              FALCON_SDK_ERR_STRUCT_TOO_SMALL);
    falcon_sdk_snapshot_array bad_array{};
    bad_array.item_size = 8;
    EXPECT_EQ(falcon_sdk_engine_snapshots(guard.engine, &bad_array),
              FALCON_SDK_ERR_STRUCT_TOO_SMALL);
}

TEST(SdkCAbiTest, Utf8ValidationAndExceptionIsolation) {
    EngineGuard guard{falcon_sdk_engine_create(nullptr, nullptr)};
    ASSERT_NE(guard.engine, nullptr);

    const char bad_sequence[] = {'h', 't', 't', 'p', ':', '/', '/',
                                 static_cast<char>(0xED), static_cast<char>(0xA0),
                                 static_cast<char>(0x80), '/', 'x', 0};
    falcon_sdk_str bad_utf8{bad_sequence, 12};
    std::uint64_t task_id = 0;
    EXPECT_NO_THROW({
        EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, &bad_utf8, nullptr, &task_id),
                  FALCON_SDK_ERR_INVALID_ARGUMENT);
    });

    const falcon_sdk_str valid_url = view("http://127.0.0.1:1/mob006.bin");
    falcon_sdk_task_options bad_dir{};
    bad_dir.size = sizeof(bad_dir);
    bad_dir.output_directory = bad_utf8;
    EXPECT_NO_THROW({
        EXPECT_EQ(falcon_sdk_engine_add_task(
                      guard.engine, &valid_url, &bad_dir, &task_id),
                  FALCON_SDK_ERR_INVALID_ARGUMENT);
    });

    // Valid UTF-8 view is accepted (ASCII subset avoids host ANSI code-page
    // conversion in DownloadTask's legacy Windows path handling).
    falcon_sdk_task_options utf8_opts{};
    utf8_opts.size = sizeof(utf8_opts);
    utf8_opts.output_filename = view("mob006-utf8.bin");
    EXPECT_NO_THROW({
        EXPECT_EQ(falcon_sdk_engine_add_task(
                      guard.engine, &valid_url, &utf8_opts, &task_id),
                  FALCON_SDK_OK);
    });

    EXPECT_NO_THROW({
        EXPECT_EQ(falcon_sdk_engine_add_task(nullptr, nullptr, nullptr, nullptr),
                  FALCON_SDK_ERR_INVALID_ARGUMENT);
        EXPECT_EQ(falcon_sdk_engine_start_task(guard.engine, 0), FALCON_SDK_ERR_NOT_FOUND);
        EXPECT_EQ(falcon_sdk_engine_adjust_task_priority(guard.engine, task_id, 99),
                  FALCON_SDK_ERR_INVALID_ARGUMENT);
        EXPECT_EQ(falcon_sdk_engine_set_max_concurrent_tasks(guard.engine, 0),
                  FALCON_SDK_ERR_INVALID_ARGUMENT);
        falcon_sdk_engine_destroy(nullptr);
        falcon_sdk_engine_unregister_callbacks(nullptr, nullptr);
    });
}

TEST(SdkCAbiTest, CallbackRegistrationAndDeregistration) {
    EngineGuard guard{falcon_sdk_engine_create(nullptr, nullptr)};
    ASSERT_NE(guard.engine, nullptr);

    CallbackCounts counts;
    falcon_sdk_callbacks callbacks{};
    callbacks.size = sizeof(callbacks);
    callbacks.on_status = on_status;
    callbacks.on_error = on_error;
    callbacks.user_data = &counts;

    std::int32_t err = FALCON_SDK_OK;
    falcon_sdk_listener* listener =
        falcon_sdk_engine_register_callbacks(guard.engine, &callbacks, &err);
    ASSERT_NE(listener, nullptr);
    EXPECT_EQ(err, FALCON_SDK_OK);

    falcon_sdk_callbacks tiny{};
    tiny.size = 4;
    EXPECT_EQ(falcon_sdk_engine_register_callbacks(guard.engine, &tiny, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_ERR_STRUCT_TOO_SMALL);

    const falcon_sdk_str callback_url = view("http://127.0.0.1:1/mob006-callback.bin");
    const falcon_sdk_str callback_url2 = view("http://127.0.0.1:1/mob006-callback2.bin");
    falcon_sdk_task_options opts{};
    opts.size = sizeof(opts);
    opts.output_directory = view(".");
    opts.output_filename = view("mob006-callback.bin");
    std::uint64_t task_id = 0;
    ASSERT_EQ(falcon_sdk_engine_add_task(
                  guard.engine, &callback_url, &opts, &task_id),
              FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_engine_start_task(guard.engine, task_id), FALCON_SDK_OK);
    const std::int32_t cancel_rc = falcon_sdk_engine_cancel_task(guard.engine, task_id);
    EXPECT_TRUE(cancel_rc == FALCON_SDK_OK || cancel_rc == FALCON_SDK_ERR_INVALID_STATE);
    EXPECT_EQ(falcon_sdk_engine_wait_all(guard.engine), FALCON_SDK_OK);
    // EventDispatcher defaults to async delivery (10 ms interval); wait for it.
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (counts.status == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    EXPECT_TRUE(counts.status > 0)
        << "status=" << counts.status << " error=" << counts.error
        << " last=" << counts.last_status;

    falcon_sdk_engine_unregister_callbacks(guard.engine, listener);
    const int before = counts.status + counts.error;

    opts.output_filename = view("mob006-callback2.bin");
    std::uint64_t second = 0;
    ASSERT_EQ(falcon_sdk_engine_add_task(
                  guard.engine, &callback_url2, &opts, &second),
              FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_engine_start_task(guard.engine, second), FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_engine_wait_all(guard.engine), FALCON_SDK_OK);
    EXPECT_EQ(counts.status + counts.error, before);
}

} // namespace

TEST(SdkCAbiTest, ExhaustiveEntryPointAndValidationPaths) {
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_INVALID_ARGUMENT), "invalid_argument");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_NOT_FOUND), "not_found");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL), "unsupported_protocol");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_INVALID_STATE), "invalid_state");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_OUT_OF_MEMORY), "out_of_memory");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_INTERNAL), "internal_error");
    EXPECT_STREQ(falcon_sdk_error_string(FALCON_SDK_ERR_CALLBACK_REGISTERED), "callback_registered");

    falcon_sdk_engine_options full_options{};
    full_options.size = sizeof(full_options);
    full_options.abi_version = FALCON_SDK_ABI_VERSION;
    full_options.max_concurrent_tasks = 2;
    full_options.max_active_data_flows = 4;
    full_options.log_level = 1;
    EngineGuard guard{falcon_sdk_engine_create(&full_options, nullptr)};
    ASSERT_NE(guard.engine, nullptr);

    EXPECT_EQ(falcon_sdk_engine_supported_protocols(nullptr, nullptr), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_supported_protocols(guard.engine, nullptr), FALCON_SDK_ERR_INVALID_ARGUMENT);
    falcon_sdk_str_array empty_array{nullptr, 0};
    falcon_sdk_string_array_free(empty_array);
    falcon_sdk_string_free({nullptr, 0});

    const falcon_sdk_str empty_url{nullptr, 0};
    std::uint64_t task_id = 0;
    EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, nullptr, nullptr, &task_id),
              FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, &empty_url, nullptr, &task_id),
              FALCON_SDK_ERR_INVALID_ARGUMENT);

    // Every UTF-8 rejection branch: invalid leading byte, overlong encoding,
    // truncated multi-byte sequence, surrogate range and out-of-range code point.
    const char* invalid_utf8[] = {
        "\x80", "\xC0\xAF", "\xE0\x80\x80", "\xED\xA0\x80",
        "\xF0\x80\x80\x80", "\xF4\x90\x80\x80", "\xC2", "\xE2\x82", "\xF0\x9F\x98"
    };
    for (const char* raw : invalid_utf8) {
        falcon_sdk_str bad{raw, static_cast<std::uint32_t>(std::strlen(raw))};
        EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, &bad, nullptr, &task_id),
                  FALCON_SDK_ERR_INVALID_ARGUMENT) << raw;
    }
    const falcon_sdk_str null_with_size{nullptr, 4};
    EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, &null_with_size, nullptr, &task_id),
              FALCON_SDK_ERR_INVALID_ARGUMENT);

    const falcon_sdk_str unknown_scheme = view("unsupported://example.invalid/file.bin");
    EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, &unknown_scheme, nullptr, &task_id),
              FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL);

    const falcon_sdk_str url = view("http://127.0.0.1:1/mob006-edge.bin");
    falcon_sdk_task_options options{};
    options.size = sizeof(options);
    options.output_directory = view(".");
    options.output_filename = view("mob006-edge.bin");
    options.max_connections = 3;
    options.timeout_seconds = 7;
    options.max_retries = 2;
    options.progress_interval_ms = 250;
    options.resume_enabled = 1;
    options.overwrite_existing = 1;
    options.create_directory = 0;
    options.verify_ssl = 0;
    ASSERT_EQ(falcon_sdk_engine_add_task(guard.engine, &url, &options, &task_id), FALCON_SDK_OK);
    ASSERT_NE(task_id, 0u);

    // All six control entry points must reject null engines and unknown ids.
    EXPECT_EQ(falcon_sdk_engine_start_task(nullptr, task_id), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_pause_task(nullptr, task_id), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_resume_task(nullptr, task_id), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_cancel_task(nullptr, task_id), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_remove_task(nullptr, task_id), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_discard_unstarted_task(nullptr, task_id), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_pause_task(guard.engine, 0), FALCON_SDK_ERR_NOT_FOUND);
    EXPECT_EQ(falcon_sdk_engine_resume_task(guard.engine, 0), FALCON_SDK_ERR_NOT_FOUND);
    EXPECT_EQ(falcon_sdk_engine_remove_task(guard.engine, 0), FALCON_SDK_ERR_NOT_FOUND);
    EXPECT_EQ(falcon_sdk_engine_discard_unstarted_task(guard.engine, 0), FALCON_SDK_ERR_NOT_FOUND);

    EXPECT_EQ(falcon_sdk_engine_adjust_task_priority(nullptr, task_id, FALCON_SDK_PRIORITY_HIGH),
              FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_adjust_task_priority(guard.engine, 0, FALCON_SDK_PRIORITY_HIGH),
              FALCON_SDK_ERR_NOT_FOUND);
    EXPECT_EQ(falcon_sdk_engine_adjust_task_priority(guard.engine, task_id,
              FALCON_SDK_PRIORITY_LOW), FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_engine_adjust_task_priority(guard.engine, task_id,
              FALCON_SDK_PRIORITY_CRITICAL), FALCON_SDK_OK);

    EXPECT_EQ(falcon_sdk_engine_wait_all(nullptr), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_set_global_speed_limit(nullptr, 1024), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_set_global_speed_limit(guard.engine, 1024), FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_engine_set_max_concurrent_tasks(nullptr, 1), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_set_max_concurrent_tasks(guard.engine, 4), FALCON_SDK_OK);

    std::uint32_t count = 0;
    EXPECT_EQ(falcon_sdk_engine_snapshot_count(nullptr, &count), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_snapshot_count(guard.engine, nullptr), FALCON_SDK_ERR_INVALID_ARGUMENT);
    ASSERT_EQ(falcon_sdk_engine_snapshot_count(guard.engine, &count), FALCON_SDK_OK);
    EXPECT_EQ(count, 1u);

    falcon_sdk_task_snapshot snap{};
    snap.size = sizeof(snap);
    EXPECT_EQ(falcon_sdk_engine_snapshot(nullptr, task_id, &snap), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_snapshot(guard.engine, task_id, nullptr), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_snapshot(guard.engine, 0, &snap), FALCON_SDK_ERR_NOT_FOUND);
    ASSERT_EQ(falcon_sdk_engine_snapshot(guard.engine, task_id, &snap), FALCON_SDK_OK);
    free_snapshot(snap);

    falcon_sdk_snapshot_array array{};
    array.item_size = sizeof(falcon_sdk_task_snapshot);
    EXPECT_EQ(falcon_sdk_engine_snapshots(nullptr, &array), FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_snapshots(guard.engine, nullptr), FALCON_SDK_ERR_INVALID_ARGUMENT);
    ASSERT_EQ(falcon_sdk_engine_snapshots(guard.engine, &array), FALCON_SDK_OK);
    ASSERT_EQ(array.count, 1u);
    falcon_sdk_snapshot_array_free(array);

    std::uint32_t remaining = 99;
    EXPECT_EQ(falcon_sdk_engine_drain_for_shutdown(nullptr, 0, &remaining),
              FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_drain_for_shutdown(guard.engine, 0, &remaining), FALCON_SDK_OK);
    EXPECT_LE(remaining, 1u);
    EXPECT_EQ(falcon_sdk_engine_drain_for_shutdown(guard.engine, 0, nullptr), FALCON_SDK_OK);

    std::int32_t err = FALCON_SDK_OK;
    EXPECT_EQ(falcon_sdk_engine_register_callbacks(nullptr, nullptr, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_ERR_INVALID_ARGUMENT);
    EXPECT_EQ(falcon_sdk_engine_register_callbacks(guard.engine, nullptr, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_ERR_INVALID_ARGUMENT);
    falcon_sdk_callbacks no_callbacks{};
    no_callbacks.size = sizeof(no_callbacks);
    EXPECT_EQ(falcon_sdk_engine_register_callbacks(guard.engine, &no_callbacks, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_ERR_INVALID_ARGUMENT);

    falcon_sdk_callbacks status_only{};
    status_only.size = sizeof(status_only);
    status_only.on_status = on_status;
    falcon_sdk_listener* listener =
        falcon_sdk_engine_register_callbacks(guard.engine, &status_only, &err);
    ASSERT_NE(listener, nullptr);
    int unknown = 0;
    falcon_sdk_engine_unregister_callbacks(
        guard.engine, reinterpret_cast<falcon_sdk_listener*>(&unknown));
    falcon_sdk_engine_unregister_callbacks(guard.engine, listener);
    falcon_sdk_engine_unregister_callbacks(guard.engine, listener);

    // Snapshot array free handles item_size variants without string fields.
    auto* short_items = static_cast<unsigned char*>(std::calloc(1, 16));
    ASSERT_NE(short_items, nullptr);
    falcon_sdk_snapshot_array short_array{
        reinterpret_cast<falcon_sdk_task_snapshot*>(short_items), 1, 16};
    EXPECT_NO_THROW(falcon_sdk_snapshot_array_free(short_array));
}

namespace {

struct CapturedError {
    int count = 0;
    std::string message;
};

void FALCON_SDK_CALL capture_error(std::uint64_t, const falcon_sdk_str* text,
                                   void* user_data) {
    auto* captured = static_cast<CapturedError*>(user_data);
    ++captured->count;
    if (text && text->data && text->size > 0) {
        captured->message.assign(text->data, text->size);
    }
}

}  // namespace

TEST(SdkCAbiTest, MultibyteUtf8AndErrorCallbackBridge) {
    EngineGuard guard{falcon_sdk_engine_create(nullptr, nullptr)};
    ASSERT_NE(guard.engine, nullptr);

    CapturedError captured;
    falcon_sdk_callbacks callbacks{};
    callbacks.size = sizeof(callbacks);
    callbacks.on_error = &capture_error;
    callbacks.user_data = &captured;
    std::int32_t err = FALCON_SDK_OK;
    falcon_sdk_listener* listener =
        falcon_sdk_engine_register_callbacks(guard.engine, &callbacks, &err);
    ASSERT_NE(listener, nullptr);

    // Valid 3-byte (CJK) and 4-byte (emoji) UTF-8 sequences must be accepted.
    const falcon_sdk_str url = view("http://127.0.0.1:1/\xe6\x96\x87\xe4\xbb\xb6.bin");
    falcon_sdk_task_options options{};
    options.size = sizeof(options);
    options.output_directory = view(".");
    options.output_filename = view("\xf0\x9f\x9a\x80.bin");
    std::uint64_t task_id = 0;
    ASSERT_EQ(falcon_sdk_engine_add_task(guard.engine, &url, &options, &task_id),
              FALCON_SDK_OK);
    ASSERT_NE(task_id, 0u);
    EXPECT_EQ(falcon_sdk_engine_start_task(guard.engine, task_id), FALCON_SDK_OK);
    EXPECT_EQ(falcon_sdk_engine_wait_all(guard.engine), FALCON_SDK_OK);

    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (captured.count == 0 && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    falcon_sdk_engine_unregister_callbacks(guard.engine, listener);
    EXPECT_GT(captured.count, 0);
    EXPECT_FALSE(captured.message.empty());
}

#if FALCON_FAILURE_INJECTION

namespace {

int& active_exception_kind() {
    static int kind = 0;
    return kind;
}

int& exception_call_index() {
    static int index = 0;
    return index;
}

int& exception_throw_on_call() {
    static int target = 0;
    return target;
}

void throw_active_exception() {
    const int call = ++exception_call_index();
    const int target = exception_throw_on_call();
    if (target > 0 && call != target) return;
    auto& kind = active_exception_kind();
    switch (kind) {
        case 0: throw falcon::UnsupportedProtocolException("unsupported");
        case 1: throw falcon::InvalidURLException("invalid url");
        case 2: throw std::invalid_argument("invalid argument");
        case 3: throw std::bad_alloc();
        default: throw std::runtime_error("internal");
    }
}

}  // namespace

TEST(SdkCAbiTest, ExceptionTranslationCoversEveryAbiErrorCategory) {
    EngineGuard guard{falcon_sdk_engine_create(nullptr, nullptr)};
    ASSERT_NE(guard.engine, nullptr);

    const std::int32_t expected[] = {
        FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL,
        FALCON_SDK_ERR_INVALID_ARGUMENT,
        FALCON_SDK_ERR_INVALID_ARGUMENT,
        FALCON_SDK_ERR_OUT_OF_MEMORY,
        FALCON_SDK_ERR_INTERNAL,
    };
    for (int kind = 0; kind < 5; ++kind) {
        active_exception_kind() = kind;
        falcon::detail::set_sdk_abi_exception_hook_for_test(&throw_active_exception);

        std::int32_t err = FALCON_SDK_OK;
        EXPECT_EQ(falcon_sdk_engine_create(nullptr, &err), nullptr);
        EXPECT_EQ(err, expected[kind]) << kind;

        falcon_sdk_callbacks callbacks{};
        callbacks.size = sizeof(callbacks);
        callbacks.on_status = &on_status;
        EXPECT_EQ(falcon_sdk_engine_register_callbacks(guard.engine, &callbacks, &err),
                  nullptr);
        EXPECT_EQ(err, expected[kind]) << kind;

        EXPECT_EQ(falcon_sdk_engine_wait_all(guard.engine), expected[kind]) << kind;
        EXPECT_EQ(falcon_sdk_engine_set_global_speed_limit(guard.engine, 1024),
                  expected[kind]) << kind;
        EXPECT_EQ(falcon_sdk_engine_set_max_concurrent_tasks(guard.engine, 2),
                  expected[kind]) << kind;
        falcon_sdk_str_array protocols{};
        EXPECT_EQ(falcon_sdk_engine_supported_protocols(guard.engine, &protocols),
                  expected[kind]) << kind;
        EXPECT_EQ(falcon_sdk_engine_add_task(guard.engine, nullptr, nullptr, nullptr),
                  expected[kind]) << kind;
        EXPECT_EQ(falcon_sdk_engine_discard_unstarted_task(guard.engine, 0),
                  expected[kind]) << kind;
        EXPECT_EQ(falcon_sdk_engine_adjust_task_priority(guard.engine, 0, 0),
                  expected[kind]) << kind;
        EXPECT_EQ(falcon_sdk_engine_drain_for_shutdown(guard.engine, 0, nullptr),
                  expected[kind]) << kind;
        falcon_sdk_task_snapshot snapshot{};
        snapshot.size = sizeof(snapshot);
        EXPECT_EQ(falcon_sdk_engine_snapshot(guard.engine, 0, &snapshot),
                  expected[kind]) << kind;
        std::uint32_t count = 0;
        EXPECT_EQ(falcon_sdk_engine_snapshot_count(guard.engine, &count),
                  expected[kind]) << kind;
        falcon_sdk_snapshot_array array{};
        EXPECT_EQ(falcon_sdk_engine_snapshots(guard.engine, &array),
                  expected[kind]) << kind;
    }
    falcon::detail::set_sdk_abi_exception_hook_for_test(nullptr);
}

TEST(SdkCAbiTest, ExceptionDuringArrayCopyCleansUpAllocatedBuffers) {
    EngineGuard guard{falcon_sdk_engine_create(nullptr, nullptr)};
    ASSERT_NE(guard.engine, nullptr);
    const falcon_sdk_str url = view("http://127.0.0.1:1/mob006-inject.bin");
    falcon_sdk_task_options opts{};
    opts.size = sizeof(opts);
    opts.output_directory = view(".");
    opts.output_filename = view("mob006-inject.bin");
    std::uint64_t task_id = 0;
    ASSERT_EQ(falcon_sdk_engine_add_task(guard.engine, &url, &opts, &task_id),
              FALCON_SDK_OK);

    active_exception_kind() = 3;  // std::bad_alloc
    exception_call_index() = 0;
    exception_throw_on_call() = 2;  // guard_abi entry succeeds, copy loop injects
    falcon::detail::set_sdk_abi_exception_hook_for_test(&throw_active_exception);

    falcon_sdk_str_array protocols{};
    EXPECT_EQ(falcon_sdk_engine_supported_protocols(guard.engine, &protocols),
              FALCON_SDK_ERR_OUT_OF_MEMORY);
    EXPECT_EQ(protocols.items, nullptr);
    EXPECT_EQ(protocols.count, 0u);

    exception_call_index() = 0;
    falcon_sdk_snapshot_array array{};
    array.item_size = sizeof(falcon_sdk_task_snapshot);
    EXPECT_EQ(falcon_sdk_engine_snapshots(guard.engine, &array),
              FALCON_SDK_ERR_OUT_OF_MEMORY);
    EXPECT_EQ(array.items, nullptr);
    EXPECT_EQ(array.count, 0u);

    falcon::detail::set_sdk_abi_exception_hook_for_test(nullptr);
    exception_throw_on_call() = 0;
}

TEST(SdkCAbiTest, ExceptionDuringCallbackUnregisterIsSwallowed) {
    EngineGuard guard{falcon_sdk_engine_create(nullptr, nullptr)};
    ASSERT_NE(guard.engine, nullptr);
    falcon_sdk_callbacks callbacks{};
    callbacks.size = sizeof(callbacks);
    callbacks.on_status = &on_status;
    std::int32_t err = FALCON_SDK_OK;
    falcon_sdk_listener* listener =
        falcon_sdk_engine_register_callbacks(guard.engine, &callbacks, &err);
    ASSERT_NE(listener, nullptr);
    ASSERT_EQ(err, FALCON_SDK_OK);

    active_exception_kind() = 4;  // std::runtime_error
    exception_call_index() = 0;
    exception_throw_on_call() = 1;
    falcon::detail::set_sdk_abi_exception_hook_for_test(&throw_active_exception);
    EXPECT_NO_THROW(falcon_sdk_engine_unregister_callbacks(guard.engine, listener));
    falcon::detail::set_sdk_abi_exception_hook_for_test(nullptr);
    exception_throw_on_call() = 0;
    falcon_sdk_engine_unregister_callbacks(guard.engine, listener);
}

TEST(SdkCAbiTest, DestroyDrainsRegisteredListenersWithoutUnregister) {
    falcon_sdk_engine* engine = falcon_sdk_engine_create(nullptr, nullptr);
    ASSERT_NE(engine, nullptr);
    CallbackCounts counts;
    falcon_sdk_callbacks callbacks{};
    callbacks.size = sizeof(callbacks);
    callbacks.on_status = &on_status;
    callbacks.user_data = &counts;
    std::int32_t err = FALCON_SDK_OK;
    EXPECT_NE(falcon_sdk_engine_register_callbacks(engine, &callbacks, &err), nullptr);
    EXPECT_EQ(err, FALCON_SDK_OK);
    EXPECT_NO_THROW(falcon_sdk_engine_destroy(engine));
}

#endif
