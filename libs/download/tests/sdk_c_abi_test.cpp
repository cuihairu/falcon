// MOB-006: C ABI conformance, struct-size evolution, UTF-8 validation,
// callback deregistration and C++ exception isolation tests.
#include <falcon/abi/sdk_abi.h>

#include <gtest/gtest.h>

#include <chrono>
#include <cstring>
#include <string>
#include <thread>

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
