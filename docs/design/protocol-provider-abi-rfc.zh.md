# PLUGCAT-007 传输协议动态 provider ABI（RFC v1）

## 状态与范围

**状态：RFC v1 + 最小第三方 provider 验证；通过 ABI 与安全评审前，协议插件不得进入可下载 catalog。**

本 RFC 定义独立于 C++ `TransferSession` 实现的纯 C11 动态 provider ABI，供第三方以独立动态库实现新的传输协议（HTTP 扩展、私有对象存储协议等）。目标是把宿主与 provider 的二进制边界、资源预算、凭据、事件线程与崩溃边界写清，并提供一个可独立编译加载的最小 provider 证明 ABI 可消费。非目标：在本次 RFC 中开放协议插件下载、在宿主进程内安全隔离未信任 native 代码、或把当前 C++ `IProtocolHandler` vtable 直接导出为动态库。

## 1. 版本与结构协商

* ABI 版本 `(MAJOR << 16) | MINOR`，当前 `FALCON_PP_ABI_VERSION = 0x00010000u`（MAJOR=1，MINOR=0）；主版本不同一律 `FALCON_PP_ERR_INCOMPATIBLE_ABI`。
* 所有由调用方分配的结构体首字段为 `uint32_t size`（字节数）；库按 `min(caller_size, library_size)` 读写并回写实际尺寸；小于 V1 最小尺寸返回 `FALCON_PP_ERR_STRUCT_TOO_SMALL`。
* 所有字符串为 UTF-8 字节视图 `{const char* data; uint32_t size}`，不保证 NUL 结尾；`data==NULL` 时 `size` 必须为 0。输入视图只在调用期间有效。
* 所有宿主分配、provider 释放或 provider 分配、宿主释放的内存统一走函数表中的 `host_free` / `provider_free`，禁止跨 CRT `free`/`delete`。
* 库导出唯一入口 `falcon_pp_query(uint32_t abi_version, const falcon_pp_host_api* host, const falcon_pp_provider_v1** out)`；返回函数表指针后，宿主通过 `provider->abi_version`、`provider->size` 与 `provider->capabilities` 复核。

## 2. 会话生命周期与预算

```c
typedef struct falcon_pp_provider_v1 {
    uint32_t size;
    uint32_t abi_version;
    uint32_t capabilities;
    int32_t (*create_session)(const falcon_pp_session_config* config,
                              falcon_pp_callbacks callbacks,
                              void* user_data,
                              falcon_pp_session** out_session);
    int32_t (*start)(falcon_pp_session* session);
    int32_t (*read_at)(falcon_pp_session* session,
                       const falcon_pp_read_request* request,
                       void* destination, uint32_t capacity,
                       uint32_t* bytes_read);
    int32_t (*cancel)(falcon_pp_session* session, uint64_t generation);
    int32_t (*statistics)(falcon_pp_session* session,
                          falcon_pp_session_stats* out_stats);
    void (*destroy_session)(falcon_pp_session* session);
    void (*provider_free)(void* ptr);
    void (*shutdown)(void);
} falcon_pp_provider_v1;
```

* `falcon_pp_session_config` 带 `size`、`url`、`stream_budget_bytes`、`output_budget_bytes`、`max_concurrency`、`deadline_ms`、`credentials_handle`（宿主不透明句柄）与 `host`（指向 `falcon_pp_host_api`）。预算为硬上限：请求超出 `stream_budget_bytes` 或累计输出超过 `output_budget_bytes` 时返回 `FALCON_PP_ERR_BUDGET_EXCEEDED` 且零字节写入、零状态变更。
* `start()` 只能调用一次；重复调用返回 `FALCON_PP_ERR_INVALID_STATE`。`read_at()` 使用 `offset`、`max_bytes`、`generation`、`expected_version`；读结果必须在 `capacity` 内，支持随机访问时须在 `capabilities` 声明 `FALCON_PP_CAP_RANDOM_ACCESS`。
* `cancel(session, generation)` 取消代次 `<= generation` 的在途读取，并投递 `FALCON_PP_EVENT_CANCELLED`；取消幂等。`destroy_session()` 必须等待在途回调排空后返回，返回后宿主才能释放 `user_data`。

## 3. 凭据、事件与线程规则

* 宿主通过 `falcon_pp_host_api.credentials_acquire(handle, falcon_pp_credential_view* out)` 与 `credentials_release(handle, view)` 提供短期不透明凭据字节；provider 不得把凭据内容写入事件、日志、错误文本或文件，并在 `credentials_expired` 时返回 `FALCON_PP_ERR_CREDENTIALS_EXPIRED`。
* 事件回调 `void (*on_event)(falcon_pp_event event, void* user_data)` 在 provider 线程执行：`FALCON_PP_EVENT_STARTED`、`PROGRESS`、`COMPLETED`、`CANCELLED`、`ERROR`。回调内禁止调用 `destroy_session`、卸载库或注销自身；事件字段仅含状态、代次与数值字节，不携带 URL 或凭据文本。
* 宿主须在 `destroy_session()` 之前停止新任务并等待在途回调完成；provider 必须在 `shutdown()` 后不再持有宿主指针。

## 4. 崩溃与隔离边界

动态 provider 是同进程 native 代码，崩溃会直接影响宿主；因此在通过 PLUGCAT-009 进程外 host/IPC 与平台 sandbox 评审前，协议 provider 只能用于本地离线验证，不得进入可下载 catalog。宿主对 provider 施加超时、预算与调用频率上限；崩溃恢复与资源上限的进程外实现属于 PLUGCAT-009。

## 5. 发布前门禁

`scripts/falcon_plugin_publish.py verify` 对 `plugin_type == "protocol"` 的 release 默认拒绝（`protocol_abi_review_required`），仅在显式提供 `--abi-review-approved <json>` 且记录包含有效 `review_id`、`abi_version=1`、`provider_sha256`（与 catalog 工件摘要一致）、`reviewer`、`approved_at` 时才允许继续；评审记录必须由发布流程签名/存档，不能由 provider 自行生成。

## 6. 最小第三方 provider 验证

`examples/protocol_provider_minimal/minimal_provider.c` 实现上述 C11 ABI 的内存协议 `mem://`：支持预算校验、单次 `start`、按偏移 `read_at`、代次取消、统计与事件回调；`host_verify.c` 通过 `dlopen`/`LoadLibraryA` 独立加载并核对 ABI 版本与能力、执行正常读取、超预算拒绝、重复 start 拒绝、取消幂等与凭据过期处理。两个目标均不链接任何 Falcon C++ 库。

## 7. 验证结果与诚实边界

本地 Windows x86_64（MSVC 14.51）验证：

* `ctest -L PLUGCAT-007`：2/2 通过。
  * `PLUGCAT-007.MinimalProviderSelfTest`：动态加载 `protocol_provider_minimal.dll`，核对 ABI 主版本协商、结构尺寸、能力位、非法 URL/过小结构拒绝、正常读取与字节内容、输出/流双预算硬上限与零副作用、重复 `start` 拒绝、取消幂等与过期代次拒绝、凭据过期、统计与 3 个会话完成事件。
  * `PLUGCAT-007.PublisherProtocolGateSelfTest`：allow 1/1（有效签名评审 + 信任根放行），forbid 7/7（缺评审、未签名评审、非授权签发密钥、工件摘要不匹配、ABI 主版本不匹配、未批准状态、缺信任根）。
* 联合 `PLUGCAT-001|PLUGCAT-004|PLUGCAT-005|PLUGCAT-006|PLUGCAT-007` 回归：16/16 通过。

诚实边界：

* 本次仅证明纯 C11 ABI 可由独立第三方动态库实现并被独立宿主消费，以及 catalog 发布门禁可阻断未经评审的协议插件；**协议插件仍不可下载、不可安装进宿主**。
* 同进程 native provider 的崩溃、内存越界与恶意 I/O 无法由本 ABI 隔离；进程外 host/IPC 与平台 sandbox 矩阵属于 `PLUGCAT-009`。
* 第三方 provider 的实际安全评审、签名评审记录存档与 Linux/macOS 实机验证尚需发布流程与 CI 证据，不在本 RFC 完成范围内。
