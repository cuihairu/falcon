// MOB-006: versioned C ABI wrapper for the Falcon download SDK.
// Every exported entry point translates C++ exceptions into int32_t error codes;
// no exception, STL type, or C++ object layout ever crosses the ABI boundary.
#include <falcon/abi/sdk_abi.h>

#include <falcon/download.hpp>
#include <falcon/exceptions.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <mutex>
#include <new>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#if FALCON_FAILURE_INJECTION
namespace {
std::atomic<void (*)()>& abi_exception_hook() {
    static std::atomic<void (*)()> hook{nullptr};
    return hook;
}
}  // namespace
namespace falcon::detail {
void set_sdk_abi_exception_hook_for_test(void (*hook)()) {
    abi_exception_hook().store(hook, std::memory_order_relaxed);
}
}  // namespace falcon::detail
#endif

namespace {

constexpr std::uint32_t kEngineOptionsV1Size =
    offsetof(falcon_sdk_engine_options, log_level) + sizeof(std::int32_t);
constexpr std::uint32_t kTaskOptionsV1Size =
    offsetof(falcon_sdk_task_options, verify_ssl) + sizeof(std::uint8_t);
constexpr std::uint32_t kCallbacksV1Size =
    offsetof(falcon_sdk_callbacks, user_data) + sizeof(void*);
constexpr std::uint32_t kSnapshotV1Size = FALCON_SDK_TASK_SNAPSHOT_V1_SIZE;

static_assert(static_cast<int>(falcon::TaskStatus::Pending) == FALCON_SDK_STATUS_PENDING, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskStatus::Preparing) == FALCON_SDK_STATUS_PREPARING, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskStatus::Downloading) == FALCON_SDK_STATUS_DOWNLOADING, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskStatus::Paused) == FALCON_SDK_STATUS_PAUSED, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskStatus::Completed) == FALCON_SDK_STATUS_COMPLETED, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskStatus::Failed) == FALCON_SDK_STATUS_FAILED, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskStatus::Cancelled) == FALCON_SDK_STATUS_CANCELLED, "ABI status enum drift");
static_assert(static_cast<int>(falcon::TaskPriority::Low) == FALCON_SDK_PRIORITY_LOW, "ABI priority enum drift");
static_assert(static_cast<int>(falcon::TaskPriority::Normal) == FALCON_SDK_PRIORITY_NORMAL, "ABI priority enum drift");
static_assert(static_cast<int>(falcon::TaskPriority::High) == FALCON_SDK_PRIORITY_HIGH, "ABI priority enum drift");
static_assert(static_cast<int>(falcon::TaskPriority::Critical) == FALCON_SDK_PRIORITY_CRITICAL, "ABI priority enum drift");

struct CallbackState {
    std::mutex mutex;
    bool alive = true;
    falcon_sdk_status_callback on_status = nullptr;
    falcon_sdk_error_callback on_error = nullptr;
    void* user_data = nullptr;
};

class SdkBridgeListener final : public falcon::IEventListener {
public:
    explicit SdkBridgeListener(std::shared_ptr<CallbackState> state)
        : state_(std::move(state)) {}

    void on_status_changed(falcon::TaskId task_id, falcon::TaskStatus old_status,
                           falcon::TaskStatus new_status) override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->alive || !state_->on_status) return;
        state_->on_status(task_id,
                          static_cast<std::int32_t>(old_status),
                          static_cast<std::int32_t>(new_status),
                          state_->user_data);
    }

    void on_error(falcon::TaskId task_id, const std::string& error_message) override {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (!state_->alive || !state_->on_error) return;
        falcon_sdk_str view{error_message.data(),
                            static_cast<std::uint32_t>(error_message.size())};
        state_->on_error(task_id, &view, state_->user_data);
    }

private:
    std::shared_ptr<CallbackState> state_;
};

bool valid_utf8(const falcon_sdk_str& str) {
    if (str.data == nullptr) return str.size == 0;
    const auto* bytes = reinterpret_cast<const unsigned char*>(str.data);
    std::uint32_t i = 0;
    while (i < str.size) {
        const unsigned char b0 = bytes[i];
        if (b0 < 0x80u) {
            ++i;
            continue;
        }
        std::uint32_t extra = 0;
        unsigned char min_cp = 0x80u;
        unsigned char max_cp = 0xBFu;
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            extra = 1;
        } else if (b0 >= 0xE0u && b0 <= 0xEFu) {
            extra = 2;
            if (b0 == 0xE0u) min_cp = 0xA0u;
            if (b0 == 0xEDu) max_cp = 0x9Fu; // no UTF-16 surrogates
        } else if (b0 >= 0xF0u && b0 <= 0xF4u) {
            extra = 3;
            if (b0 == 0xF0u) min_cp = 0x90u;
            if (b0 == 0xF4u) max_cp = 0x8Fu; // <= U+10FFFF
        } else {
            return false;
        }
        if (i + extra >= str.size) return false;
        const unsigned char b1 = bytes[i + 1];
        if (b1 < min_cp || b1 > max_cp) return false;
        for (std::uint32_t k = 2; k <= extra; ++k) {
            const unsigned char bk = bytes[i + k];
            if (bk < 0x80u || bk > 0xBFu) return false;
        }
        i += extra + 1;
    }
    return true;
}

std::string to_utf8_string(const falcon_sdk_str& str) {
    if (!valid_utf8(str)) throw std::invalid_argument("invalid UTF-8 string view");
    if (str.data == nullptr || str.size == 0) return {};
    return std::string(str.data, str.size);
}

falcon_sdk_str dup_str(const std::string& text) {
    if (text.empty()) return {nullptr, 0};
    auto* copy = static_cast<char*>(std::malloc(text.size()));
    if (!copy) throw std::bad_alloc();
    std::memcpy(copy, text.data(), text.size());
    return {copy, static_cast<std::uint32_t>(text.size())};
}

void free_sdk_str(falcon_sdk_str str) {
    if (str.data) std::free(const_cast<char*>(str.data));
}

std::int32_t map_exception() noexcept {
    try {
        throw;
    } catch (const falcon::UnsupportedProtocolException&) {
        return FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL;
    } catch (const falcon::InvalidURLException&) {
        return FALCON_SDK_ERR_INVALID_ARGUMENT;
    } catch (const std::invalid_argument&) {
        return FALCON_SDK_ERR_INVALID_ARGUMENT;
    } catch (const std::bad_alloc&) {
        return FALCON_SDK_ERR_OUT_OF_MEMORY;
    } catch (...) {
        return FALCON_SDK_ERR_INTERNAL;
    }
}

void set_error(std::int32_t* out_error, std::int32_t code) noexcept {
    if (out_error) *out_error = code;
}

#if FALCON_FAILURE_INJECTION
void inject_sdk_abi_exception() {
    if (auto* hook = abi_exception_hook().load(std::memory_order_relaxed)) hook();
}
#else
inline void inject_sdk_abi_exception() noexcept {}
#endif

// Single exception-isolation boundary shared by every C entry point.
template <typename Fn>
std::int32_t guard_abi(Fn&& fn) noexcept {
    try {
        inject_sdk_abi_exception();
        return fn();
    } catch (...) {
        return map_exception();
    }
}

void fill_snapshot(falcon_sdk_task_snapshot* out, std::uint32_t caller_size,
                   const falcon::TaskSnapshot& snapshot) {
    const std::uint32_t written = std::min(caller_size,
                                           static_cast<std::uint32_t>(sizeof(falcon_sdk_task_snapshot)));
    std::memset(out, 0, written);
    const auto fits = [&](std::size_t field_offset, std::size_t field_size) {
        return field_offset + field_size <= written;
    };
    out->size = written;
    if (fits(offsetof(falcon_sdk_task_snapshot, task_id), sizeof(out->task_id)))
        out->task_id = snapshot.key.task_id;
    if (fits(offsetof(falcon_sdk_task_snapshot, status), sizeof(out->status)))
        out->status = static_cast<std::int32_t>(snapshot.status);
    if (fits(offsetof(falcon_sdk_task_snapshot, priority), sizeof(out->priority)))
        out->priority = static_cast<std::int32_t>(snapshot.priority);
    if (fits(offsetof(falcon_sdk_task_snapshot, downloaded_bytes), sizeof(out->downloaded_bytes)))
        out->downloaded_bytes = snapshot.downloaded_bytes;
    if (fits(offsetof(falcon_sdk_task_snapshot, total_bytes), sizeof(out->total_bytes)))
        out->total_bytes = snapshot.total_bytes;
    if (fits(offsetof(falcon_sdk_task_snapshot, speed), sizeof(out->speed)))
        out->speed = snapshot.speed;
    if (fits(offsetof(falcon_sdk_task_snapshot, progress), sizeof(out->progress)))
        out->progress = snapshot.progress;
    if (fits(offsetof(falcon_sdk_task_snapshot, url), sizeof(out->url)))
        out->url = dup_str(snapshot.url);
    if (fits(offsetof(falcon_sdk_task_snapshot, output_path), sizeof(out->output_path)))
        out->output_path = dup_str(snapshot.output_path);
    if (fits(offsetof(falcon_sdk_task_snapshot, error_message), sizeof(out->error_message)))
        out->error_message = dup_str(snapshot.error_message);
    if (fits(offsetof(falcon_sdk_task_snapshot, generation), sizeof(out->generation)))
        out->generation = snapshot.generation;
    if (fits(offsetof(falcon_sdk_task_snapshot, revision), sizeof(out->revision)))
        out->revision = snapshot.revision;
}

} // namespace

// Opaque handle definitions must live at global scope to match the C header's
// forward declarations (no anonymous-namespace shadows).
struct falcon_sdk_listener {
    std::unique_ptr<falcon::IEventListener> bridge;
    std::shared_ptr<CallbackState> state;
};

struct falcon_sdk_engine {
    std::unique_ptr<falcon::DownloadEngine> impl;
    std::vector<std::unique_ptr<falcon_sdk_listener>> listeners;

    ~falcon_sdk_engine() {
        // Unregister every listener before the engine dies; callback user_data
        // remains valid until unregister_callbacks() returns to the caller.
        for (auto& listener : listeners) {
            if (listener && listener->state && listener->bridge && impl) {
                // EventDispatcher holds listeners_mutex_ for the whole process_event
                // loop; remove_listener() therefore drains in-flight callbacks.
                impl->remove_listener(listener->bridge.get());
                {
                    std::lock_guard<std::mutex> lock(listener->state->mutex);
                    listener->state->alive = false;
                }
            }
        }
        listeners.clear();
    }
};

extern "C" {

uint32_t falcon_sdk_abi_version(void) {
    return FALCON_SDK_ABI_VERSION;
}

int32_t falcon_sdk_abi_compatible(uint32_t caller_version) {
    return FALCON_SDK_ABI_COMPATIBLE(caller_version)
               ? FALCON_SDK_OK
               : FALCON_SDK_ERR_INCOMPATIBLE_ABI;
}

const char* falcon_sdk_error_string(int32_t error_code) {
    switch (error_code) {
        case FALCON_SDK_OK: return "ok";
        case FALCON_SDK_ERR_INVALID_ARGUMENT: return "invalid_argument";
        case FALCON_SDK_ERR_INCOMPATIBLE_ABI: return "incompatible_abi";
        case FALCON_SDK_ERR_STRUCT_TOO_SMALL: return "struct_too_small";
        case FALCON_SDK_ERR_NOT_FOUND: return "not_found";
        case FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL: return "unsupported_protocol";
        case FALCON_SDK_ERR_INVALID_STATE: return "invalid_state";
        case FALCON_SDK_ERR_OUT_OF_MEMORY: return "out_of_memory";
        case FALCON_SDK_ERR_INTERNAL: return "internal_error";
        case FALCON_SDK_ERR_CALLBACK_REGISTERED: return "callback_registered";
        default: return "unknown_error";
    }
}

falcon_sdk_engine* falcon_sdk_engine_create(
    const falcon_sdk_engine_options* options, int32_t* out_error) {
    set_error(out_error, FALCON_SDK_OK);
    try {
        inject_sdk_abi_exception();
        falcon::EngineConfig config;
        if (options) {
            if (options->size < kEngineOptionsV1Size) {
                set_error(out_error, FALCON_SDK_ERR_STRUCT_TOO_SMALL);
                return nullptr;
            }
            if (options->abi_version != 0 &&
                !FALCON_SDK_ABI_COMPATIBLE(options->abi_version)) {
                set_error(out_error, FALCON_SDK_ERR_INCOMPATIBLE_ABI);
                return nullptr;
            }
            if (options->max_concurrent_tasks != 0)
                config.max_concurrent_tasks = options->max_concurrent_tasks;
            if (options->max_active_data_flows != 0)
                config.max_active_data_flows = options->max_active_data_flows;
            if (options->log_level >= 0)
                config.log_level = options->log_level;
        }
        auto wrapper = std::make_unique<falcon_sdk_engine>();
        wrapper->impl = falcon::create_download_engine(config);
        return wrapper.release();
    } catch (...) {
        set_error(out_error, map_exception());
        return nullptr;
    }
}

void falcon_sdk_engine_destroy(falcon_sdk_engine* engine) {
    try {
        delete engine;
    } catch (...) {
        // Destroy must never throw across the ABI boundary.
    }
}

int32_t falcon_sdk_engine_supported_protocols(
    falcon_sdk_engine* engine, falcon_sdk_str_array* out_protocols) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl || !out_protocols) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        out_protocols->items = nullptr;
        out_protocols->count = 0;
        const auto protocols = engine->impl->get_supported_protocols();
        if (protocols.empty()) return FALCON_SDK_OK;
        auto* items = static_cast<falcon_sdk_str*>(
            std::calloc(protocols.size(), sizeof(falcon_sdk_str)));
        if (!items) return FALCON_SDK_ERR_OUT_OF_MEMORY;
        try {
#if FALCON_FAILURE_INJECTION
            inject_sdk_abi_exception();
#endif
            for (std::size_t i = 0; i < protocols.size(); ++i)
                items[i] = dup_str(protocols[i]);
        } catch (...) {
            for (std::size_t i = 0; i < protocols.size(); ++i)
                free_sdk_str(items[i]);
            std::free(items);
            return map_exception();
        }
        out_protocols->items = items;
        out_protocols->count = static_cast<std::uint32_t>(protocols.size());
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_add_task(
    falcon_sdk_engine* engine, const falcon_sdk_str* url,
    const falcon_sdk_task_options* options, uint64_t* out_task_id) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl || !url || !out_task_id)
            return FALCON_SDK_ERR_INVALID_ARGUMENT;
        const std::string text = to_utf8_string(*url);
        if (text.empty()) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        if (!engine->impl->is_url_supported(text))
            return FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL;

        falcon::DownloadOptions opts;
        if (options) {
            if (options->size < kTaskOptionsV1Size)
                return FALCON_SDK_ERR_STRUCT_TOO_SMALL;
            if (options->output_directory.data || options->output_directory.size)
                opts.output_directory = to_utf8_string(options->output_directory);
            if (options->output_filename.data || options->output_filename.size)
                opts.output_filename = to_utf8_string(options->output_filename);
            if (options->max_connections != 0) opts.max_connections = options->max_connections;
            if (options->timeout_seconds != 0) opts.timeout_seconds = options->timeout_seconds;
            if (options->max_retries != 0) opts.max_retries = options->max_retries;
            if (options->progress_interval_ms != 0)
                opts.progress_interval_ms = options->progress_interval_ms;
            if (options->resume_enabled != 255) opts.resume_enabled = options->resume_enabled != 0;
            if (options->overwrite_existing != 255)
                opts.overwrite_existing = options->overwrite_existing != 0;
            if (options->create_directory != 255) opts.create_directory = options->create_directory != 0;
            if (options->verify_ssl != 255) opts.verify_ssl = options->verify_ssl != 0;
        }
        const auto task = engine->impl->add_task(text, opts);
        if (!task) return FALCON_SDK_ERR_INVALID_STATE;
        *out_task_id = task->id();
        return FALCON_SDK_OK;
    });
}

namespace {

std::int32_t control_task(
    falcon_sdk_engine* engine, std::uint64_t task_id,
    bool (falcon::DownloadEngine::*action)(falcon::TaskId)) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        if (!engine->impl->get_task_snapshot(task_id)) return FALCON_SDK_ERR_NOT_FOUND;
        return (engine->impl.get()->*action)(task_id)
                   ? FALCON_SDK_OK
                   : FALCON_SDK_ERR_INVALID_STATE;
    });
}

} // namespace

int32_t falcon_sdk_engine_start_task(falcon_sdk_engine* engine, uint64_t task_id) {
    return control_task(engine, task_id, &falcon::DownloadEngine::start_task);
}

int32_t falcon_sdk_engine_pause_task(falcon_sdk_engine* engine, uint64_t task_id) {
    return control_task(engine, task_id, &falcon::DownloadEngine::pause_task);
}

int32_t falcon_sdk_engine_resume_task(falcon_sdk_engine* engine, uint64_t task_id) {
    return control_task(engine, task_id, &falcon::DownloadEngine::resume_task);
}

int32_t falcon_sdk_engine_cancel_task(falcon_sdk_engine* engine, uint64_t task_id) {
    return control_task(engine, task_id, &falcon::DownloadEngine::cancel_task);
}

int32_t falcon_sdk_engine_remove_task(falcon_sdk_engine* engine, uint64_t task_id) {
    return control_task(engine, task_id, &falcon::DownloadEngine::remove_task);
}

int32_t falcon_sdk_engine_discard_unstarted_task(falcon_sdk_engine* engine, uint64_t task_id) {
    return control_task(engine, task_id, &falcon::DownloadEngine::discard_unstarted_task);
}

int32_t falcon_sdk_engine_adjust_task_priority(
    falcon_sdk_engine* engine, uint64_t task_id, int32_t priority) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        if (priority < FALCON_SDK_PRIORITY_LOW || priority > FALCON_SDK_PRIORITY_CRITICAL)
            return FALCON_SDK_ERR_INVALID_ARGUMENT;
        if (!engine->impl->get_task_snapshot(task_id)) return FALCON_SDK_ERR_NOT_FOUND;
        return engine->impl->adjust_task_priority(
                   task_id, static_cast<falcon::TaskPriority>(priority))
                   ? FALCON_SDK_OK
                   : FALCON_SDK_ERR_INVALID_STATE;
    });
}

int32_t falcon_sdk_engine_wait_all(falcon_sdk_engine* engine) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        engine->impl->wait_all();
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_drain_for_shutdown(
    falcon_sdk_engine* engine, uint32_t timeout_ms, uint32_t* out_remaining_count) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        const auto remaining = engine->impl->drain_for_shutdown(
            std::chrono::milliseconds(timeout_ms));
        if (out_remaining_count)
            *out_remaining_count = static_cast<std::uint32_t>(remaining.size());
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_snapshot(
    falcon_sdk_engine* engine, uint64_t task_id, falcon_sdk_task_snapshot* out_snapshot) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl || !out_snapshot) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        if (out_snapshot->size < kSnapshotV1Size) return FALCON_SDK_ERR_STRUCT_TOO_SMALL;
        const auto snapshot = engine->impl->get_task_snapshot(task_id);
        if (!snapshot) return FALCON_SDK_ERR_NOT_FOUND;
        const std::uint32_t caller_size = out_snapshot->size;
        fill_snapshot(out_snapshot, caller_size, *snapshot);
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_snapshot_count(
    falcon_sdk_engine* engine, uint32_t* out_count) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl || !out_count) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        *out_count = static_cast<std::uint32_t>(engine->impl->get_task_snapshots().size());
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_snapshots(
    falcon_sdk_engine* engine, falcon_sdk_snapshot_array* out_array) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl || !out_array) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        out_array->items = nullptr;
        out_array->count = 0;
        if (out_array->item_size < kSnapshotV1Size)
            return FALCON_SDK_ERR_STRUCT_TOO_SMALL;
        const auto snapshots = engine->impl->get_task_snapshots();
        if (snapshots.empty()) return FALCON_SDK_OK;
        const std::uint32_t item_size = std::min(
            out_array->item_size,
            static_cast<std::uint32_t>(sizeof(falcon_sdk_task_snapshot)));
        auto* items = static_cast<falcon_sdk_task_snapshot*>(
            std::calloc(snapshots.size(), item_size));
        if (!items) return FALCON_SDK_ERR_OUT_OF_MEMORY;
        try {
#if FALCON_FAILURE_INJECTION
            inject_sdk_abi_exception();
#endif
            for (std::size_t i = 0; i < snapshots.size(); ++i) {
                auto* slot = reinterpret_cast<falcon_sdk_task_snapshot*>(
                    reinterpret_cast<unsigned char*>(items) + i * item_size);
                slot->size = item_size;
                fill_snapshot(slot, item_size, snapshots[i]);
            }
        } catch (...) {
            falcon_sdk_snapshot_array array{items,
                static_cast<std::uint32_t>(snapshots.size()), item_size};
            falcon_sdk_snapshot_array_free(array);
            return map_exception();
        }
        out_array->items = items;
        out_array->count = static_cast<std::uint32_t>(snapshots.size());
        out_array->item_size = item_size;
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_set_global_speed_limit(
    falcon_sdk_engine* engine, uint64_t bytes_per_second) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl) return FALCON_SDK_ERR_INVALID_ARGUMENT;
        engine->impl->set_global_speed_limit(bytes_per_second);
        return FALCON_SDK_OK;
    });
}

int32_t falcon_sdk_engine_set_max_concurrent_tasks(
    falcon_sdk_engine* engine, uint32_t max_tasks) {
    return guard_abi([&]() -> std::int32_t {
        if (!engine || !engine->impl || max_tasks == 0)
            return FALCON_SDK_ERR_INVALID_ARGUMENT;
        engine->impl->set_max_concurrent_tasks(max_tasks);
        return FALCON_SDK_OK;
    });
}

falcon_sdk_listener* falcon_sdk_engine_register_callbacks(
    falcon_sdk_engine* engine, const falcon_sdk_callbacks* callbacks,
    int32_t* out_error) {
    set_error(out_error, FALCON_SDK_OK);
    try {
        inject_sdk_abi_exception();
        if (!engine || !engine->impl || !callbacks) {
            set_error(out_error, FALCON_SDK_ERR_INVALID_ARGUMENT);
            return nullptr;
        }
        if (callbacks->size < kCallbacksV1Size) {
            set_error(out_error, FALCON_SDK_ERR_STRUCT_TOO_SMALL);
            return nullptr;
        }
        if (!callbacks->on_status && !callbacks->on_error) {
            set_error(out_error, FALCON_SDK_ERR_INVALID_ARGUMENT);
            return nullptr;
        }
        auto state = std::make_shared<CallbackState>();
        state->on_status = callbacks->on_status;
        state->on_error = callbacks->on_error;
        state->user_data = callbacks->user_data;
        auto bridge = std::make_unique<SdkBridgeListener>(state);
        auto* raw_bridge = bridge.get();
        engine->impl->add_listener(raw_bridge);
        auto token = std::make_unique<falcon_sdk_listener>();
        token->bridge = std::move(bridge);
        token->state = std::move(state);
        auto* result = token.get();
        engine->listeners.push_back(std::move(token));
        return result;
    } catch (...) {
        set_error(out_error, map_exception());
        return nullptr;
    }
}

void falcon_sdk_engine_unregister_callbacks(
    falcon_sdk_engine* engine, falcon_sdk_listener* listener) {
    try {
        if (!engine || !listener) return;
#if FALCON_FAILURE_INJECTION
        inject_sdk_abi_exception();
#endif
        auto it = std::find_if(engine->listeners.begin(), engine->listeners.end(),
                               [listener](const std::unique_ptr<falcon_sdk_listener>& p) {
                                   return p.get() == listener;
                               });
        if (it == engine->listeners.end()) return;
        // Remove from the dispatcher first: its listeners_mutex_ covers the
        // entire process_event loop, so no callback can be in flight afterwards.
        // Avoid holding state->mutex while acquiring listeners_mutex_ (lock order).
        if (engine->impl) engine->impl->remove_listener(it->get()->bridge.get());
        {
            std::lock_guard<std::mutex> lock(it->get()->state->mutex);
            it->get()->state->alive = false;
        }
        engine->listeners.erase(it);
    } catch (...) {
        // Unregister must never throw across the ABI boundary.
    }
}

void falcon_sdk_free(void* ptr) {
    std::free(ptr);
}

void falcon_sdk_string_free(falcon_sdk_str str) {
    free_sdk_str(str);
}

void falcon_sdk_string_array_free(falcon_sdk_str_array array) {
    if (!array.items) return;
    for (std::uint32_t i = 0; i < array.count; ++i)
        free_sdk_str(array.items[i]);
    std::free(array.items);
}

void falcon_sdk_snapshot_array_free(falcon_sdk_snapshot_array array) {
    if (!array.items) return;
    const std::uint32_t item_size = std::min(
        array.item_size, static_cast<std::uint32_t>(sizeof(falcon_sdk_task_snapshot)));
    if (item_size >= offsetof(falcon_sdk_task_snapshot, url) + sizeof(falcon_sdk_str)) {
        for (std::uint32_t i = 0; i < array.count; ++i) {
            auto* slot = reinterpret_cast<falcon_sdk_task_snapshot*>(
                reinterpret_cast<unsigned char*>(array.items) + i * item_size);
            free_sdk_str(slot->url);
            if (item_size >= offsetof(falcon_sdk_task_snapshot, output_path) + sizeof(falcon_sdk_str))
                free_sdk_str(slot->output_path);
            if (item_size >= offsetof(falcon_sdk_task_snapshot, error_message) + sizeof(falcon_sdk_str))
                free_sdk_str(slot->error_message);
        }
    }
    std::free(array.items);
}

} // extern "C"
