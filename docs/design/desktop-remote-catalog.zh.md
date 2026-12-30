# PLUGCAT-002 桌面远程 catalog 浏览

## 目标与边界

在桌面「插件市场 → 远程目录」中管理官方或自建 catalog trust root，浏览远程签名目录并以明确原因呈现兼容状态、发布者、版本、许可、权限、更新说明与安装后重启要求。目录签名失败、过期、时钟异常、发布者/密钥未获授权或密钥被撤销时，界面明确报告原因并**禁止安装**（不产生可安装条目）。

本任务覆盖**浏览、信任根管理与安装门禁展示**；实际下载、隔离区校验与原子暂存由 `PLUGCAT-003` 独立 updater 承担，真实 DLL 加载由宿主完成。信任根与目录 URL 由用户添加，不预置未经核验的官方根。

## 实现结构

* `libs/drives/include/falcon/drives/remote_catalog_browser.hpp` / `src/remote_catalog_browser.cpp`（Qt-free 服务，PLUGCAT-003 起由桌面与独立 updater 共用）
  * `CatalogTrustRoot` / `CatalogReleaseView` / `CatalogBrowseResult`：信任根、发布视图与状态（`Ok` / `FetchFailed` / `InvalidDocument` / `InvalidSignature` / `Expired` / `ClockAnomaly` / `UntrustedPublisher` / `RevokedKey`）。
  * `catalog_canonical_json()`：按 UTF-8 键序输出紧凑 JSON，拒绝浮点等非规范数字，与 `scripts/falcon_plugin_catalog.py` 的 `canonical_bytes()` 对齐。
  * `catalog_verify_ed25519()`：OpenSSL `EVP_PKEY_new_raw_public_key(EVP_PKEY_ED25519)` 真验签（32 字节原始公钥 + 64 字节签名）。
  * `RemoteCatalogBrowser`：
    * `add_trust_root()` / `remove_trust_root()` / `load()`：先验签 PLUGCAT-004 trust root schema v1（根自签名、键授权范围、有效期、撤销、继任键），再持久化到 `<plugins>/.catalog-trust-roots.json`；重载时对存储的原始根文档重新验签，损坏存储直接拒绝而非信任。
    * `browse()`：通过注入 `FetchFn` 获取目录 → 校验 PLUGCAT-001 schema v2 与 `publisher.public_key` Ed25519 签名 → 检查 `updated_at` 30 天新鲜度与 1 天时钟容差 → 逐个信任根执行发布者/密钥/目录 ID/有效期/撤销/轮换裁决 → 产出带 `compatibility_reason` 的发布视图（`compatible`、`revoked_release`、`platform_mismatch`、`abi_mismatch`、`falcon_version_mismatch`）。
    * 原生插件（`drive` / `protocol` / `resource_browser`）标记 `restart_required = true`，`ui` 类型标记 `false`。

* `apps/desktop/src/pages/remote_catalog_page.hpp`（Qt 页面）
  * 信任根列表与官方/自建添加、移除入口；URL 浏览输入；状态横幅；发布卡片逐项展示发布者、版本、许可、权限、更新说明、兼容原因与重启要求。
  * 仅在 `result.install_allowed() && release.compatible` 时显示安装入口（PLUGCAT-003 起弹出确认对话框并启动独立 updater）；签名/有效期失败时显示 `安装已禁止` 且不渲染安装按钮。
  * 生产环境注入 `make_qt_catalog_fetch()`（`QNetworkAccessManager`，10 秒超时，仅接受 HTTP 200），测试注入内存 `FetchFn` 与 `InstallHandler`。

* `apps/desktop/src/pages/plugin_market.hpp`：新增「远程目录」标签页，按 `QSysInfo` 与 `FALCON_VERSION_STRING` 注入当前平台/版本与 ABI 1。

## 验证与诚实边界

`falcon_desktop_remote_catalog_tests` 6/6（`ctest -L PLUGCAT-002`）：使用 OpenSSL 真 Ed25519 密钥生成真实签名 trust root 与 catalog，覆盖规范 JSON 与验签、信任根持久化/篡改/移除、兼容性与撤销原因、篡改签名/过期/未来时间戳/抓取失败、未授权发布者/撤销密钥/无信任根，以及 Qt offscreen 页面渲染与签名失败禁用安装。连同 `Market*` 回归共 37/37 通过。

诚实边界：目前仓库未内置官方 trust root 文档与官方远程 catalog URL，故「官方根」导入需用户提供真实已签名文档；无 GUI 图形会话截图验收；`falcon-desktop` 目标编译与链接通过，本地 post-build `windeployqt` 因环境中 `Qt6Multimedia.dll` 缺失而失败（与本次代码无关，测试运行使用 `falcon_desktop_test_runtime` 拷贝的 Qt DLL）。
