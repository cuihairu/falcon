# PLUGCAT-006 发布者打包、校验工具与平台 CI

## 目标与边界

为插件发布者提供可离线复现的打包与发布前校验工具，并在 Windows、Linux、macOS 三平台执行一致的发布证据采集。工具基于 PLUGCAT-001 签名目录 schema v2 与 PLUGCAT-004 信任根授权，使用 Node 内置 Ed25519 真签名与 Python `hashlib` 真实文件摘要；不连接真实目录服务、不发布到任何公共存储，也不替代宿主安装器对动态库的实际加载与沙箱隔离。

## 工具契约

`scripts/falcon_plugin_publish.py` 提供五个命令：

* `package --manifest <json> --artifact <file> --private-key <pem> --catalog-out <json> [--trust-root <root>] [--now <ISO>] [--sidecar <file>]`
  从发布者 manifest v1 与真实工件文件计算 `length` 与 SHA-256，生成 PLUGCAT-001 catalog v2 条目并写 `<artifact>.sha256` 伴随文件；对规范 UTF-8 JSON 做 Ed25519 签名，签名后再次执行 `validate_catalog(..., verify_signature=True)`；提供 `--trust-root` 时还须通过 PLUGCAT-004 `authorize_catalog()`。manifest 输入检查 schema 版本、catalog/channel/publisher/key ID、语义版本范围、ABI、平台/架构、依赖、权限、SPDX 风格许可、`artifact_url`/`artifact_name` 与非空发布说明。
* `verify --catalog <json> --artifact-dir <dir> [--trust-root <root>] [--platform <id>] [--host-abi <n>] [--falcon-version <semver>] [--channel <channel>] [--expect-release <id>] [--report <json>] [--now <ISO>]`
  按顺序输出结构化检查报告（每项 `pass`/`fail` 与 `reason_code`）：`schema`、`signature`、`canonical`（文件字节去尾换行后必须等于规范 JSON）、`trust_root`（可选）、`artifact_hash`（工件真实 SHA-256、字节长度与 `.sha256` 伴随文件）、`abi`、`dependencies`（依赖可解析且无环）、`license`、`platform`、`release_notes`、`selection`（按 Falcon 版本、平台、ABI、channel 选出目标 release）。仅全部通过时退出码为 0。
* `platform-verify --platform <id> --commit <sha> --run-id <id> --report <json> [--test-dir <dir>] [--build-config <cfg>] [--matrix-out <json>]`
  运行发布工具自测与 `ctest -L 'PLUGCAT-005|PLUGCAT-006'`，按真实 CTest 用例把结果映射到六项平台生命周期检查：`package_signature`、`install`、`upgrade`、`failure_recovery`、`rollback`、`restart_load`，并写出平台证据报告与机器可读矩阵记录。
* `platform-record` / `check-matrix`：合并 CI 产物到 `docs/design/plugin-publish-platform-matrix.json` 并校验三平台记录完整、同一提交、含全部六项通过检查。

## 平台 CI

* `.github/workflows/plugin-publish-verify.yml`：在 `windows-latest`、`ubuntu-latest`、`macos-latest` 上运行发布工具自测与真实工件打包/验签/校验样例，上传各平台 `report.json`。
* `.github/workflows/cmake-multi-platform.yml`：在既有 CMake 构建矩阵中新增 `Verify plugin publish & lifecycle (PLUGCAT-006)` 步骤，每平台仅一个构建组合执行 `platform-verify`，上传 `plugin-publish-platform-matrix.json` 与 `plugin-publish-report.json` 证据；这样安装、升级、失败恢复、回滚、签名与重启生效的结果均来自三平台真实 C++ `PluginLifecycleGuard` 用例与真实 Ed25519 签名往返，而非静态声明。

## 验证

`scripts/falcon_plugin_publish.py self-test`（CTest `PLUGCAT-006.PublisherSelfTest`）：真 Ed25519 密钥与信任根往返 allow 1/1；forbid 14/14 覆盖同长度篡改工件、截断工件、损坏伴随文件、目录签名篡改、非规范 JSON、未授权签发密钥、主机 ABI 不兼容、未解析依赖、依赖环、非 SPDX 许可、空发布说明、平台/架构不匹配、manifest 非法 ABI 与不完整平台矩阵。`PLUGCAT-006.PlatformMatrixClean` 校验机器可读矩阵 `docs/design/plugin-publish-platform-matrix.json` 的三平台记录与六项生命周期字段，不把 `untested` 当作通过。

当前矩阵实测状态：`windows-x86_64` 为 `verified`（本地 Windows MSVC Ninja Release 真签名打包/校验自测与 `ctest -L PLUGCAT-005|PLUGCAT-006` 11/11，证据 `evidence=local`）；`linux-x86_64` 与 `macos-x86_64` 为 `untested`（`ci_runner_queued`，对应 CI 运行 `52624083478` 仍在 GitHub Actions 排队，尚未取得真实三平台证据）。CI 一旦在 Linux/macOS 完成 `platform-verify`，按 `platform-record` 回填后即可将对应状态更新为 `verified` 并归档 PLUGCAT-006。

## 诚实边界

发布工具验证的是目录与工件完整性、兼容性和生命周期状态机；宿主仍需按 PLUGCAT-003 执行真实下载隔离区、DLL 加载、崩溃隔离和重启后实际版本回读。平台矩阵记录的是 CI 构建/测试证据，不等同于终端用户真机图形会话验收。
