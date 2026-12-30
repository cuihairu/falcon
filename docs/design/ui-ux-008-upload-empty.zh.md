# UI-UX-008 上传任务与上传历史空状态契约

2026-12-30 · [原型入口](../design/ui-next/index.html?screen=uploading&empty=1) · [逐屏核对](../design/ui-next/qt-parity.zh.md#我的上传--我的分享) · 来源提交 `698e4df0`

## 三态区分

Qt-free 事实源 `apps/desktop/src/services/upload_empty_policy.{hpp,cpp}`：

| 场景 | 标题 | 主操作 | 次操作 | 筛选栏 |
|---|---|---|---|---|
| 上传空队列 | 还没有上传任务 | 选择文件做种 | 查看上传历史 | 隐藏 |
| 上传历史空 | 还没有上传记录 | 查看上传任务 | — | 隐藏 |
| 有数据但筛选无结果 | 没有匹配的资源 | — | — | 保留（可清除筛选） |

`is_bt_seed_candidate(url, completed, has_seed_total_size)` 只把已完成的 `magnet:`/`bt:` 或带做种尺寸的 BT 任务列为候选，避免把普通 HTTP 下载误当种源。

## Qt 接线与诚实边界

- `UploadPage` 用 `uploadEmptyState` 容器替代纯文本标签，包含 `uploadEmptyTitle`、`uploadEmptyDetail`、`uploadEmptyPrimary`、`uploadEmptySecondary`，并在空队列时隐藏 `uploadFilterBar`。
- 主窗在 `on_tasks_refreshed()` 通过 `set_seed_candidates(tasks)` 提供全量快照；点击「选择文件做种」打开候选列表 `seedCandidateList`，仅展示已完成 BT 任务，选中后发出 `seed_requested(id)`。
- 宿主对 `seed_requested` 如实提示：生产引擎在下载完成后按全局做种策略自动启动做种，当前无按需启动做种的 RPC，不伪造原型的「等待连接」状态；无候选时弹窗明示「当前没有可重新做种的已完成 BT 任务」。
- 「查看上传历史」/「查看上传任务」经 `show_history_requested` / `show_uploads_requested` 切换到对应页；停止最后一个做种任务后回到空态并提供历史入口。

## 验证

- Qt-free：`UploadEmptyPolicyTest` 2 项。
- Qt：`UploadEmptyPageTest` 6 项（空队列双入口、历史空态返回、筛选空态保留筛选栏、停止最后任务进入空态、候选列表选中发信号、无候选如实提示）。
- `ctest -L UI-UX-008` 8/8；上传/托盘/设置/下载联合 81/81 通过。
- 候选列表为真实已完成 BT 任务，非模拟做种；真实 BT 种子元数据与做种策略是否允许重新做种仍需实机与引擎 RPC 支持后核验。
