# PLUGCAT-003 独立 updater 与一键安装

## 目标与边界

在 `PLUGCAT-001`（签名目录 schema v2）、`PLUGCAT-002`（桌面远程目录浏览与信任根管理）、`PLUGCAT-004`（信任根授权）与 `PLUGCAT-005`（生命周期保护）基础上，把桌面「一键安装」接入独立进程 `falcon-market-updater`。运行中的应用不加载新下载的库；updater 独立复核用户确认的目录、版本与工件摘要，任何变化都要求重新确认；下载、校验与原子暂存失败时保持活动版本不变且不执行插件代码。

## 用户确认与变更重确认

`CatalogInstallConfirmation` 记录 `confirmation_id`、`catalog_url`、`catalog_id`、`release_id`、`plugin_id`、`version`、`artifact_url`、`artifact_sha256`、`artifact_length` 与 `permissions`，持久化在 `<quarantine>/catalog-confirmations.json`。桌面点击兼容 `drive` release 的安装入口时展示对话框（发布者、版本、SHA-256、长度、权限、更新说明与重启要求），确认后生成确认文档并启动独立 updater；确认文件经命令行传入 `--confirmation`。

`install()` 每次都重新抓取并验签目录、重新由信任根裁决发布者/密钥授权，并逐项比对上述确认字段；若目录/版本/摘要/长度/权限/URL 任一变化，返回 `confirmation_changed` 且零副作用，必须重新确认。

## 隔离区校验与原子暂存

1. `RemoteCatalogBrowser::browse()` 验证目录 Ed25519 签名、30 天新鲜度、信任根授权与兼容性（`compatible`、`platform_mismatch`、`abi_mismatch`、`falcon_version_mismatch`、`revoked_release`）。目录级签名即绑定工件 SHA-256 与权限声明。
2. 工件经注入 `CatalogFetchFn` 下载，先校验精确长度与 SHA-256（`sha256_bytes`），再写入 `<quarantine>/<plugin>-<version>.payload.tmp` 并复核落盘摘要。
3. `PluginLifecycleGuard`（`plugin-lifecycle.journal`）按 `DependencyPolicy::RequireRestart` 裁决并保留上一已验证版本；相同版本且相同摘要的幂等重装不触发 `no_version_change`。
4. 备份当前活动文件与版本记录后，将隔离区载荷原子 rename 到 `<plugins_dir>/<plugin>.plugin` 并写入 `<plugin>.active.json`（版本、release/catalog ID、SHA-256、`restart_required`）。任何阶段失败都会恢复备份，活动版本不变；失败原因追加 `<quarantine>/install-diagnostics.jsonl`。
5. 重启后 `--readback` 通过 `CatalogReleaseInstaller::readback_active_version()` 核对活动版本记录、落盘载荷 SHA-256 与可选加载器探针，输出版本与失败诊断。

本地离线签名 catalog 继续支持：`falcon-market-updater --index <local.json>` 原路径不变；新 `--install-release` 的 `--catalog` 与 `--confirmation` 也接受本地文件路径，供离线或 CI 验证。

## 实现位置

* `libs/drives/include/falcon/drives/remote_catalog_browser.hpp` / `src/remote_catalog_browser.cpp`：从桌面服务上移到 `falcon_drives`，由桌面页面与独立 updater 共用同一套信任根与目录验签逻辑。
* `libs/drives/include/falcon/drives/catalog_release_installer.hpp` / `src/catalog_release_installer.cpp`：确认、下载、校验、隔离区暂存、原子提升、回滚与回读。
* `apps/market_updater/src/main.cpp`：新增 `--install-release`（退出码 0 成功 / 2 目录或确认拒绝 / 1 下载与暂存失败）与 `--readback`；保留 `--index` / `--emit-index`。
* `apps/desktop/src/pages/remote_catalog_page.hpp`：确认对话框、确认文档生成与 `QProcess` 启动独立 updater（支持注入 `InstallHandler` 供测试）。

## 验证与诚实边界

Windows MSVC Ninja Release 实测：`ctest -L PLUGCAT-003` 7/7（5 项 C++ 真 Ed25519 签名夹具测试 + 脚本自测 1/1 + updater CLI 集成 allow 2/2、forbid 4/4，覆盖篡改签名、变更确认、同长度篡改工件、安装后篡改回读与本地离线目录），联合 `PLUGCAT-002|003|005` 23/23。

诚实边界：桌面未预置官方 trust root 与远程目录 URL；真实 DLL 插件加载由宿主与 `PluginLoader` 完成，updater 只落盘暂存并提示重启，不执行插件代码；`falcon-desktop` 编译与链接通过，本地 post-build `windeployqt` 因环境中 `Qt6Multimedia.dll` 缺失而失败（与本次代码无关）。
