# PLUGCAT-008 存储/资源浏览器动态 provider ABI（RFC v1）

## 状态与范围

**状态：RFC v1 + 独立第三方最小 provider 消费验证；通过 ABI 与安全评审前，资源浏览器插件不得进入可下载 catalog。**

本 RFC 定义独立于 C++ `IResourceBrowser` 的纯 C11 动态 provider ABI，供第三方存储服务以独立动态库提供列举、元数据、认证 secret、分页/取消与错误语义。禁止把当前 C++ `IResourceBrowser` vtable 直接导出为动态库分发。非目标：在宿主进程内安全隔离未信任 native 代码（见 `PLUGCAT-009`），或开放插件下载安装。

## 1. 版本、结构与内存边界

* ABI 版本 `(MAJOR << 16) | MINOR`，当前 `FALCON_RB_ABI_VERSION = 0x00010000u`；主版本不同一律返回 `FALCON_RB_ERR_INCOMPATIBLE_ABI`。
* 所有调用方分配的结构体首字段为 `uint32_t size`，按 `min(caller_size, library_size)` 协商；过小返回 `FALCON_RB_ERR_STRUCT_TOO_SMALL`（`create_browser`/`stat`/`list` 对输入结构不合法返回 `FALCON_RB_ERR_INVALID_ARGUMENT`，输出结构过小同步拒绝）。
* 字符串与键值视图 `{const char* data; uint32_t size}` 为 UTF-8 字节视图，不保证 NUL 结尾；输入视图只在调用期间有效。
* 宿主分配内存由 `host_api.host_free` 释放；provider 分配的 `falcon_rb_list_page.entries` 必须由宿主调用 `provider->provider_free()` 释放，字符串、`etag`、`mime_type` 与 `metadata` 视图指向 provider 存储，仅在同一浏览器下一次调用或 `destroy_browser()` 之前有效。

## 2. 宿主能力与凭据隔离

`falcon_rb_host_api` 提供四类受控能力：

```c
void (*host_free)(void* ptr);
int32_t (*secret_acquire)(void* secret_handle, falcon_rb_secret_view* out);
void (*secret_release)(void* secret_handle, const falcon_rb_secret_view* view);
int32_t (*network_get)(void* network_handle, const falcon_rb_bytes* url,
                       const falcon_rb_bytes* authorization_header,
                       uint32_t timeout_ms, falcon_rb_http_response* out_response);
void (*network_release)(void* network_handle, falcon_rb_http_response* response);
```

* provider 只拿到不透明 `secret_handle` 与 `network_handle`，**不直接持有明文长期凭据或 socket**；短期不透明 secret 由宿主按次签发与回收，过期返回 `FALCON_RB_ERR_SECRET_EXPIRED`，服务端拒绝返回 `FALCON_RB_ERR_AUTH_REJECTED`。
* 所有网络出口经宿主 `network_get`，受超时与宿主网络策略约束；响应体由宿主分配，provider 必须调用 `network_release`。
* `authorization_header` 由宿主按受控方式提供；provider 不得将 secret 内容写入事件、元数据、日志或文件。

## 3. 生命周期、列举与分页

```c
typedef struct falcon_rb_provider_v1 {
    uint32_t size;
    uint32_t abi_version;
    uint32_t capabilities;
    int32_t (*create_browser)(const falcon_rb_browser_config*,
                              falcon_rb_callbacks, void* user_data,
                              falcon_rb_browser** out_browser);
    int32_t (*connect)(falcon_rb_browser*);
    int32_t (*list)(falcon_rb_browser*, const falcon_rb_list_request*,
                    falcon_rb_list_page* out_page);
    int32_t (*stat)(falcon_rb_browser*, const falcon_rb_stat_request*,
                    falcon_rb_entry* out_entry);
    int32_t (*cancel)(falcon_rb_browser*, uint64_t generation);
    int32_t (*statistics)(falcon_rb_browser*, falcon_rb_browser_stats*);
    void (*destroy_browser)(falcon_rb_browser*);
    void (*provider_free)(void* ptr);
    void (*shutdown)(void);
} falcon_rb_provider_v1;
```

* `create_browser()` 校验 URL scheme 与 `falcon_rb_browser_config` 边界；`connect()` 只能成功一次，重复调用返回 `FALCON_RB_ERR_INVALID_STATE`。
* `list()` 使用 `path`、`page_token`、`max_entries`、`generation`、`include_metadata`；`max_entries` 超过宿主配置的 `max_page_entries` 一律 `FALCON_RB_ERR_PAGE_LIMIT_EXCEEDED` 且零副作用。返回页含 `entry_count`、`next_page_token`、`truncated` 与 `status_code`，空 token 表示终止；条目含 `resource_type`、`content_size_bytes`、`modified_epoch`、`etag`、`mime_type` 与可选的 `metadata` 键值对。
* `stat()` 按 `path` 返回单条目，路径不存在返回 `FALCON_RB_ERR_IO`。
* `cancel(browser, generation)` 取消代次 `<= generation` 的在途操作并投递 `FALCON_RB_EVENT_CANCELLED`，幂等；取消后代次须显式递增才能继续。
* 事件回调 `on_event(const falcon_rb_event*, void* user_data)` 仅携带事件类型、代次、条目数与数值状态码，不携带凭据或 URL；回调内禁止调用 `destroy_browser` 或卸载库。`destroy_browser()` 返回后宿主才能释放 `user_data`；`shutdown()` 后 provider 不得持有宿主指针。

## 4. 发布前门禁

`scripts/falcon_plugin_publish.py verify` 对 `plugin_type == "protocol"` 与 `plugin_type == "resource_browser"` 默认拒绝（`protocol_abi_review_required`），仅在提供 `--abi-review-approved <json>` 且评审记录包含有效 `review_id`、`status="approved"`、对应任务号（`PLUGCAT-007` / `PLUGCAT-008`）、`abi_major=1`、`release_id`、工件 SHA-256、`reviewer`、`approved_at` 并由信任根授权的发布者 Ed25519 签名时放行。评审记录由发布流程签名与存档，provider 不能自签。

## 5. 独立 provider 消费验证

`examples/resource_browser_provider_minimal/minimal_provider.c` 实现只读 `memfs://` provider（3 个条目、分页、元数据、宿主 secret 与 HTTP 状态探针、按代次取消、统计），`host_verify.c` 通过 `LoadLibraryA`/`dlopen` 独立加载并验证 ABI 协商、结构尺寸、非法 scheme、过期/错误 secret、宿主网络失败、分页与页面内存释放、超限拒绝、stat、取消幂等、统计与事件回调；两者均不链接任何 Falcon C++ 库。

## 6. 验证结果与诚实边界

本地 Windows x86_64（MSVC 14.51）验证：`ctest -L PLUGCAT-008` 2/2 通过；联合 `PLUGCAT-005|006|007|008` 16/16 通过。其中发布门禁自测 allow 1/1、forbid 2/2（缺评审、错误任务号）。

诚实边界：

* 本 RFC 仅证明 C11 ABI 可由独立第三方动态库实现并被独立宿主消费，以及 catalog 门禁阻断未经评审的资源浏览器插件；不开放可下载插件安装。
* 同进程 native provider 崩溃、内存越界与恶意网络行为无法由本 ABI 隔离；进程外 host/IPC 与平台 sandbox 矩阵属于 `PLUGCAT-009`。
* 真实云盘 OAuth、元数据分页边界与 Linux/macOS 实机验证不在本 RFC 范围内。
