# 任务检查点与恢复契约（ARCH-024）

本文件定义 Falcon 两种任务持久化介质共享的检查点字段、版本与恢复规则，以及各介质特有字段。实现入口为 `libs/core/include/falcon/task_checkpoint.hpp`；一致性用例见 `libs/core/tests/support/task_checkpoint_conformance.hpp`，分别由文件介质与 SQLite 介质运行同一组用例。

## 1. 共享字段

| 字段 | 类型 | 说明 |
|---|---|---|
| `task_id` | `TaskId` | 任务标识，非零 |
| `url` | `string` | 下载源地址 |
| `output_path` | `string` | 当前输出路径 |
| `status` | `TaskStatus` | 任务状态枚举（0..6） |
| `downloaded_bytes` | `Bytes` | 已下载字节 |
| `total_bytes` | `Bytes` | 总字节 |
| `speed` | `BytesPerSecond` | 最近速度 |
| `error_message` | `string` | 失败原因 |
| `priority` | `TaskPriority` | 任务优先级 |

## 2. 版本映射

- 共享检查点契约版本：`kTaskCheckpointVersion = 1`。
- 文件状态格式：`falcon_task_state <format_version> <checkpoint_version>`，当前 `format_version = 5`、`checkpoint_version = 1`。省略第三字段的旧档按共享 v1 读取；第三字段不等于 1 时拒绝加载。
- SQLite 结构版本：`schema_version = 5`（`schema_meta` 记录 1..5），承载共享检查点 v1；旧库按 `schema_steps()` 正向迁移，不会降级。

## 3. 恢复规则

1. 状态值不在 `[0, 6]` → `Pending`；优先级不在 `[Low, Critical]` → `Normal`。
2. 文件状态恢复把活动状态（`Preparing` / `Downloading`）降级为 `Paused`：恢复后的任务不会自动开始。
3. Daemon 的 SQLite 恢复由 `TaskRecoveryService` 按 `status` 与介质特有的 `run_requested` 显式决定重启动作，保留活动状态以维持 daemon 重启续传契约；未知状态不会进入启动集合。
4. SQLite 检查点顺序按 `(generation, revision)` 字典序严格递增；旧于或等于当前版本的观测被忽略（重复投递幂等）。实现统一使用 `checkpoint_is_newer()`。
5. 单条损坏记录必须隔离：坏行/坏行文本不得使同介质中的健康记录不可读。文件加载跳过损坏的 `task` 行；SQLite 解析失败时回退默认 `DownloadOptions`，并对越界字段套用共享恢复规则。

## 4. 各介质特有字段

### 文件状态（`libs/core`）
- 完整 `DownloadOptions`（含自定义请求头、代理、客户端证书与私钥）。
- 状态格式头与逐版本字段追加规则（v2 优先级、v3 自动改名、v4 条件 GET、v5 客户端证书）。
- 全量快照替换：一次 `save_state` / `load_state` 覆盖全部任务，无单调递增版本列。

### SQLite（`apps/daemon`）
- `generation`、`revision`：检查点单调版本；`run_requested`：用户启动意图。
- `progress`、`created_at` / `updated_at` / `completed_at`。
- `options_json`：敏感项只保存受控凭据引用（见 ARCH-022）。
- `pull_segments` 分片位图、`task_file_operations` 输出改名/移动意图、`falcon_visible()` 清理守卫。
- `schema_meta` 迁移历史与 WAL / synchronous=NORMAL 配置。

## 5. 一致性验证

两种介质执行相同的四个用例：
1. `SharedRecoveryRules`：共享版本、状态/优先级恢复与版本比较规则。
2. `LegacyVersionReadsWithSharedDefaults`：旧版本读取（文件 v1、SQLite v1 基线）与共享默认值恢复。
3. `CurrentVersionRoundTrip`：当前版本往返，核对全部共享字段。
4. `CorruptRecordIsIsolated`：损坏中间记录后，前后健康记录仍精确可读。
