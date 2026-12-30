# UI-UX-003 完成后找文件契约

2026-12-30 · 对应 `docs/design/ui-next/qt-ux-plan.zh.md#ui-ux-003`（F-06、F-07）

## 实现锚点

| 关注点 | 实现 |
|---|---|
| Qt-free 命名与多段后缀策略 | `apps/desktop/src/services/completed_file_policy.{hpp,cpp}`：`basename`/`parent_name`/`folder_of`/`display_name`/`kind_of`/`kind_label` |
| 我的资源 | `apps/desktop/src/pages/my_library_page.{hpp,cpp}`：8 类分类计数、时间倒序、做种状态、同名消歧、完整路径 tooltip 与「打开文件夹」「复制路径」 |
| 下载页已完成视图 | `apps/desktop/src/pages/download_page.{hpp,cpp}`：空态两按钮、筛选空态「清除筛选」、文件名/类型/路径表达与我的资源统一 |
| 回归测试 | `completed_file_policy_test.cpp`（3 项）+ `completed_file_page_test.cpp`（4 项） |

## 已完成空状态

| 场景 | 隐藏 | 控件 |
|---|---|---|
| 无完成记录 | 表头/表格、筛选框、文件操作 | 「新建下载」（`new_task_requested`）、「查看下载任务」（切回下载中视图） |
| 有记录但筛选无结果 | 表头/表格、文件操作 | 保留筛选框与「清除筛选」 |

## 文件定位表达与分类

- 目录显示末级名称；当完成集合内存在同名异目录文件时，显示 `末级父目录/文件名`（如 `beta/same.zip`、`alpha/same.zip`）消歧；完整路径始终在文件名 tooltip 与「复制路径」按钮中可查阅/复制。
- 两页统一文件名、类型文案与「打开文件夹」按钮（tooltip 给出文件夹绝对路径）；「打开文件夹」与「复制路径」均只作用于对应记录的 `output_path`。
- 多段扩展名优先于单段：`.tar.gz`、`.tar.bz2`、`.tar.xz`、`.tar.zst`、`.zip.001`、`.7z.001` 等归入「压缩包」，`.iso`、`.img`、`.vhd`/`.vmdk`/`.qcow2` 等归入「镜像」，未知后缀归入「资料」；ZIP / tar.gz / ISO / 未知格式分别计入对应分类。
- 我的资源按 `completed_at` 倒序（同秒按任务 ID 稳定回退），保留 `seeding_active`/`upload_active` 的「做种中」标识与播放/收藏入口。

## 验证与诚实边界

- 验证：`ctest -L UI-UX-003` 4/4、`CompletedFilePolicyTest` 3/3，联合 `MyLibraryPage`/`DownloadPage`/`ResourceSite`/`SettingsPage`/`FeatureFlags` 共 90/90 通过。
- 「打开文件夹」在 offscreen 测试中只核对目标路径与按钮绑定，不实际拉起 Explorer/Finder；真实系统文件管理器选中行为仍需在 `UI-RD-002` 桌面实机验收中核对。
- 复制路径依赖剪贴板，offscreen 下由 QApplication 提供内存剪贴板验证。
