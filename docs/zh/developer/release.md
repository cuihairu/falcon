# 发布流程

Falcon 当前通过 GitHub Actions 发布滚动 Nightly。仓库没有正式版本自动发布流程；正式版必须由用户明确指定版本号并下达发布指令。

## 发布边界

- Nightly 可由定时任务或 `workflow_dispatch` 手动触发。
- 不得自行改版本号、创建正式版标签或发布 GitHub Release。
- 未通过构建与测试的二进制不得作为正式版本发布。
- 版本来源当前存在 `0.1.0` 与 `0.2.0` 分裂，统一版本号需由用户决策；详见本页英文版 `release.md` 的版本来源表。

## Nightly 验收

发布前确认：

1. `cmake-multi-platform.yml` 的所有目标平台构建通过，并确认测试实际运行。
2. `todo.md` 中仍开放的发布验收项已完成，或明确等待真实设备/外部条件。
3. 当前能力边界以仓库根目录的 `README_CURRENT.md` 为准；已完成实现经过保留在 `changelog/`。
4. AppImage、Windows、macOS、浏览器扩展、OpenWrt、NAS 和 Relay 产物清单与 `.github/workflows/nightly-build.yml` 一致。

## 正式发布步骤

用户明确指定版本号并要求发布后：

1. 将版本号来源统一到 `libs/core/include/falcon/version.hpp`，同步 CLI、daemon 和打包信息。
2. 将变更合入 `main`，等待全平台 CI 通过。
3. 对本次候选包执行完整测试与跨平台验收。
4. 核对 Nightly 打包流程仍能产出所需文件。
5. 准备变更说明和安装文档，等待用户确认后再创建标签并发布。

## 回滚

Nightly 产物有问题时，删除对应资产并重新运行 Nightly。正式版发现严重问题时，按用户指示撤回标签和 Release，并发布修复版本。
