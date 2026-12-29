/**
 * @file sdk_abi.h
 * @brief Falcon Download SDK 版本化 C ABI（纯 C11）
 *
 * 这是 C / Swift / Kotlin-Native / Rust 等无 C++ 运行时的调用方与 Falcon
 * 下载引擎之间的稳定二进制契约。与插件 ABI (falcon/abi/drive_api.h) 独立演进。
 *
 * 稳定性规则：
 *  - 头文件可被 C11 编译器直接包含，不依赖 C++、STL 或第三方库。
 *  - ABI 版本为 (MAJOR << 16) | MINOR；主版本相同即兼容。破坏性变更必须
 *    提升 MAJOR，并在引擎创建时拒绝不兼容的调用方版本。
 *  - 每个调用方分配的结构体首字段是 size（字节数）；库接受 >= V1 最小尺寸
 *    的结构体，尾部新增字段按版本追加。输出结构体只写入
 *    min(caller_size, library_size) 字节，并把实际写入字节数回写 size，
 *    因此「旧调用方 + 新库」与「新调用方 + 旧库」均可安全工作。
 *  - 所有字符串是 UTF-8 字节视图 {data,size}，不保证 NUL 结尾；data 为 NULL
 *    时 size 必须为 0。输入视图只在调用期间有效，库不保留其指针。
 *  - 所有由库分配并由调用方释放的内存（字符串、数组、快照数组）必须用
 *    falcon_sdk_free() 释放，禁止跨 CRT 用 free/delete 混放。
 *  - 任何 C++ 异常都在 wrapper 边界转换为 int32_t 错误码，绝不跨 ABI 抛出。
 *  - 回调在引擎内部线程执行；禁止在回调内 destroy 引擎或注销自身。
 *    falcon_sdk_engine_unregister_callbacks() 返回后保证不再触发回调，
 *    此时调用方才能释放 user_data。
 */
#ifndef FALCON_SDK_ABI_H
#define FALCON_SDK_ABI_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && !defined(__GNUC__)
#  define FALCON_SDK_CALL __cdecl
#else
#  define FALCON_SDK_CALL
#endif

#if defined(_WIN32) && defined(FALCON_SDK_SHARED)
#  if defined(FALCON_SDK_BUILDING)
#    define FALCON_SDK_API __declspec(dllexport)
#  else
#    define FALCON_SDK_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) || defined(__clang__)
#  define FALCON_SDK_API __attribute__((visibility("default")))
#else
#  define FALCON_SDK_API
#endif

#define FALCON_SDK_ABI_MAJOR 1u
#define FALCON_SDK_ABI_MINOR 0u
#define FALCON_SDK_ABI_VERSION \
    ((uint32_t)((FALCON_SDK_ABI_MAJOR << 16) | FALCON_SDK_ABI_MINOR))
#define FALCON_SDK_ABI_COMPATIBLE(v) \
    (((uint32_t)(v) >> 16) == FALCON_SDK_ABI_MAJOR)

/* ==========================================================================
 * 错误码（int32_t；0 成功，负数失败）
 * ========================================================================== */

#define FALCON_SDK_OK                       0
#define FALCON_SDK_ERR_INVALID_ARGUMENT    -1
#define FALCON_SDK_ERR_INCOMPATIBLE_ABI    -2
#define FALCON_SDK_ERR_STRUCT_TOO_SMALL    -3
#define FALCON_SDK_ERR_NOT_FOUND           -4
#define FALCON_SDK_ERR_UNSUPPORTED_PROTOCOL -5
#define FALCON_SDK_ERR_INVALID_STATE       -6
#define FALCON_SDK_ERR_OUT_OF_MEMORY       -7
#define FALCON_SDK_ERR_INTERNAL            -8
#define FALCON_SDK_ERR_CALLBACK_REGISTERED -9

/* ==========================================================================
 * 状态与优先级常量（与 C++ falcon::TaskStatus / TaskPriority 对齐）
 * ========================================================================== */

#define FALCON_SDK_STATUS_PENDING     0
#define FALCON_SDK_STATUS_PREPARING   1
#define FALCON_SDK_STATUS_DOWNLOADING 2
#define FALCON_SDK_STATUS_PAUSED      3
#define FALCON_SDK_STATUS_COMPLETED   4
#define FALCON_SDK_STATUS_FAILED      5
#define FALCON_SDK_STATUS_CANCELLED   6

#define FALCON_SDK_PRIORITY_LOW      0
#define FALCON_SDK_PRIORITY_NORMAL   1
#define FALCON_SDK_PRIORITY_HIGH     2
#define FALCON_SDK_PRIORITY_CRITICAL 3

/* ==========================================================================
 * POD 类型
 * ========================================================================== */

/** UTF-8 字符串视图（不保证 NUL 结尾；data==NULL 时 size 必须为 0）。 */
typedef struct falcon_sdk_str {
    const char* data;
    uint32_t size;
} falcon_sdk_str;

/** 由库分配的字符串数组；每项必须单独 falcon_sdk_free()。 */
typedef struct falcon_sdk_str_array {
    falcon_sdk_str* items;
    uint32_t count;
} falcon_sdk_str_array;

/** 不透明引擎句柄。 */
typedef struct falcon_sdk_engine falcon_sdk_engine;

/** 不透明回调注册令牌。 */
typedef struct falcon_sdk_listener falcon_sdk_listener;

/** 引擎创建选项（v1；尾部可扩展）。 */
typedef struct falcon_sdk_engine_options {
    uint32_t size;                   /* sizeof(falcon_sdk_engine_options) */
    uint32_t abi_version;            /* 0 或 FALCON_SDK_ABI_VERSION */
    uint32_t max_concurrent_tasks;   /* 0 = 默认 */
    uint32_t max_active_data_flows;  /* 0 = 默认 */
    int32_t log_level;               /* -1 = 默认 */
} falcon_sdk_engine_options;

/** 任务创建选项（v1；尾部可扩展）。 */
typedef struct falcon_sdk_task_options {
    uint32_t size;
    falcon_sdk_str output_directory; /* 空视图 = "." */
    falcon_sdk_str output_filename;  /* 空视图 = 自动推导 */
    uint32_t max_connections;        /* 0 = 默认 */
    uint32_t timeout_seconds;        /* 0 = 默认 */
    uint32_t max_retries;            /* 0 = 默认 */
    uint32_t progress_interval_ms;   /* 0 = 默认 */
    uint8_t resume_enabled;          /* 0/1；255 = 默认 */
    uint8_t overwrite_existing;      /* 0/1 */
    uint8_t create_directory;        /* 0/1；255 = 默认 */
    uint8_t verify_ssl;              /* 0/1；255 = 默认 */
} falcon_sdk_task_options;

/** 任务快照（v1 到 error_message 为止；v2 追加 generation/revision）。 */
typedef struct falcon_sdk_task_snapshot {
    uint32_t size;                   /* 调用方 sizeof；返回实际写入字节数 */
    uint64_t task_id;
    int32_t status;                  /* FALCON_SDK_STATUS_* */
    int32_t priority;                /* FALCON_SDK_PRIORITY_* */
    uint64_t downloaded_bytes;
    uint64_t total_bytes;
    uint64_t speed;
    float progress;
    falcon_sdk_str url;
    falcon_sdk_str output_path;
    falcon_sdk_str error_message;
    /* v2 尾部扩展字段；旧调用方传入较小 size 时不会被写入 */
    uint64_t generation;
    uint64_t revision;
} falcon_sdk_task_snapshot;

#define FALCON_SDK_TASK_SNAPSHOT_V1_SIZE \
    (offsetof(falcon_sdk_task_snapshot, error_message) + sizeof(falcon_sdk_str))

/** 快照数组。调用方设置 item_size（例如 sizeof(falcon_sdk_task_snapshot)
 *  或 FALCON_SDK_TASK_SNAPSHOT_V1_SIZE）；库回写实际每项写入字节数。 */
typedef struct falcon_sdk_snapshot_array {
    falcon_sdk_task_snapshot* items;
    uint32_t count;
    uint32_t item_size;
} falcon_sdk_snapshot_array;

/* ==========================================================================
 * 回调契约
 * ========================================================================== */

typedef void (FALCON_SDK_CALL *falcon_sdk_status_callback)(
    uint64_t task_id, int32_t old_status, int32_t new_status, void* user_data);

typedef void (FALCON_SDK_CALL *falcon_sdk_error_callback)(
    uint64_t task_id, const falcon_sdk_str* message, void* user_data);

typedef struct falcon_sdk_callbacks {
    uint32_t size;
    falcon_sdk_status_callback on_status;
    falcon_sdk_error_callback on_error;
    void* user_data;
} falcon_sdk_callbacks;

/* ==========================================================================
 * 版本与错误查询
 * ========================================================================== */

/** 返回已加载库编译时的 ABI 版本。 */
FALCON_SDK_API uint32_t FALCON_SDK_CALL falcon_sdk_abi_version(void);

/** 判断调用方 ABI 版本是否与本库兼容；返回 FALCON_SDK_OK 或
 *  FALCON_SDK_ERR_INCOMPATIBLE_ABI。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_abi_compatible(uint32_t caller_version);

/** 返回错误码对应的静态只读描述；调用方不得释放。 */
FALCON_SDK_API const char* FALCON_SDK_CALL falcon_sdk_error_string(int32_t error_code);

/* ==========================================================================
 * 引擎生命周期
 * ========================================================================== */

/** 创建引擎。options 可为 NULL（使用默认值）。失败时 *out_error 写入错误码
 *  （out_error 可为 NULL）并返回 NULL。 */
FALCON_SDK_API falcon_sdk_engine* FALCON_SDK_CALL falcon_sdk_engine_create(
    const falcon_sdk_engine_options* options, int32_t* out_error);

/** 销毁引擎并等待在途任务退出；NULL 安全；不抛异常。 */
FALCON_SDK_API void FALCON_SDK_CALL falcon_sdk_engine_destroy(falcon_sdk_engine* engine);

/** 查询已编译协议名列表。返回的字符串数组由调用方用
 *  falcon_sdk_string_array_free() 释放。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_supported_protocols(
    falcon_sdk_engine* engine, falcon_sdk_str_array* out_protocols);

/* ==========================================================================
 * 任务控制
 * ========================================================================== */

/** 添加任务并写入 out_task_id。失败时返回错误码，不修改 *out_task_id。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_add_task(
    falcon_sdk_engine* engine, const falcon_sdk_str* url,
    const falcon_sdk_task_options* options, uint64_t* out_task_id);

FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_start_task(
    falcon_sdk_engine* engine, uint64_t task_id);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_pause_task(
    falcon_sdk_engine* engine, uint64_t task_id);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_resume_task(
    falcon_sdk_engine* engine, uint64_t task_id);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_cancel_task(
    falcon_sdk_engine* engine, uint64_t task_id);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_remove_task(
    falcon_sdk_engine* engine, uint64_t task_id);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_discard_unstarted_task(
    falcon_sdk_engine* engine, uint64_t task_id);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_adjust_task_priority(
    falcon_sdk_engine* engine, uint64_t task_id, int32_t priority);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_wait_all(
    falcon_sdk_engine* engine);
/** 在 timeout_ms 内等待在途任务退出；*out_remaining_count 为超时仍未退出的数量。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_drain_for_shutdown(
    falcon_sdk_engine* engine, uint32_t timeout_ms, uint32_t* out_remaining_count);

/* ==========================================================================
 * 快照读取
 * ========================================================================== */

/** 读取单个任务快照；调用方初始化 out_snapshot->size 为自己的结构体尺寸。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_snapshot(
    falcon_sdk_engine* engine, uint64_t task_id, falcon_sdk_task_snapshot* out_snapshot);

/** 读取当前任务数。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_snapshot_count(
    falcon_sdk_engine* engine, uint32_t* out_count);

/** 读取全部任务快照；调用方初始化 out_array->item_size，返回数组由
 *  falcon_sdk_snapshot_array_free() 释放。 */
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_snapshots(
    falcon_sdk_engine* engine, falcon_sdk_snapshot_array* out_array);

/* ==========================================================================
 * 引擎配置热更新
 * ========================================================================== */

FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_set_global_speed_limit(
    falcon_sdk_engine* engine, uint64_t bytes_per_second);
FALCON_SDK_API int32_t FALCON_SDK_CALL falcon_sdk_engine_set_max_concurrent_tasks(
    falcon_sdk_engine* engine, uint32_t max_tasks);

/* ==========================================================================
 * 回调注册与注销
 * ========================================================================== */

/** 注册回调并返回不透明令牌；失败时 *out_error 写入错误码。 */
FALCON_SDK_API falcon_sdk_listener* FALCON_SDK_CALL falcon_sdk_engine_register_callbacks(
    falcon_sdk_engine* engine, const falcon_sdk_callbacks* callbacks,
    int32_t* out_error);

/** 注销回调并等待在途回调结束；NULL 安全；不抛异常。 */
FALCON_SDK_API void FALCON_SDK_CALL falcon_sdk_engine_unregister_callbacks(
    falcon_sdk_engine* engine, falcon_sdk_listener* listener);

/* ==========================================================================
 * 内存所有权：库分配的任何字符串/数组只能用以下函数释放
 * ========================================================================== */

FALCON_SDK_API void FALCON_SDK_CALL falcon_sdk_free(void* ptr);
FALCON_SDK_API void FALCON_SDK_CALL falcon_sdk_string_free(falcon_sdk_str str);
FALCON_SDK_API void FALCON_SDK_CALL falcon_sdk_string_array_free(falcon_sdk_str_array array);
FALCON_SDK_API void FALCON_SDK_CALL falcon_sdk_snapshot_array_free(falcon_sdk_snapshot_array array);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* FALCON_SDK_ABI_H */
