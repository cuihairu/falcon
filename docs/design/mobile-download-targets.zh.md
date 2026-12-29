# MOB-004 下载目标与文件生命周期抽象

## 目标与边界

衔接 ARCH-016，扩展 `<falcon/download_output.hpp>` 的 `IDownloadOutput`：引入三类目标（`FilePath`、授权 URI、文件描述符）、按能力选择随机写入或顺序暂存，以及显式的两阶段 `publish()` / `abort()` 生命周期。既有的 `make_file_output()` 与 `DownloadOutputFactory` 保持不变，确保 SDK-010 API 基线零回归。

实现位于 `<falcon/download_target.hpp>` 与 `libs/core/src/download_target.cpp`，仅依赖 `falcon_core`；平台相关的授权 URI（Android SAF `content://`、iOS security-scoped bookmark、HarmonyOS 授权 URI）与文件描述符语义由宿主通过 `ITargetAuthority` 注入，核心不引入平台 SDK。

## 契约

* `DownloadTarget`：`kind`、`path`、`uri`、`authorization_token`、`file_descriptor`（借用句柄，不拥有/不关闭）、`expected_size`、`allow_replace`（默认 false，禁止无意覆盖已有用户文件）。
* `TargetCapabilities`：`random_write`、`seekable`、`stage_and_publish`；`stage_and_publish=false` 时 factory 直接拒绝，绝不绕过发布闸门直写最终目标。
* `TargetWriteMode`：`RandomAccess`（基于 `PositionedOutput` 随机写入私有 `.part`，支持乱序偏移）或 `Sequential`（只接受 `offset == written_bytes` 的连续写入，适用于不可寻址目标）。
* `ITargetAuthority`：`authorize()`（创建与每次写入、发布时复核）、`capabilities()`、`staging_path()`（私有暂存位置）、`publish()`（宿主完成最终发布，如 SAF 提交或原子 rename）。
* `DefaultTargetAuthority` 仅授权 `FilePath`，发布采用原子 `std::filesystem::rename`（跨设备时先复制成功再删暂存）；对授权 URI / 文件描述符返回 `host_authority_required`，防止把 URI 误当本地路径。
* `IDownloadTargetSink::publish()`：先复核授权，拒绝空暂存（`empty_staging`）与小于 `expected_size` 的不完整暂存（`incomplete_bytes`），发布前释放 OS 文件句柄以避免 Windows 共享冲突；失败时保留 `.part` 供重试且绝不删除用户目标；成功才标记 `is_published()`。
* `abort()`：只删除本次 `.part` 暂存，绝不触碰最终目标。每次创建会清除该目标身份对应的陈旧 `.part`（身份经 FNV-1a 摘要映射到私有目录，避免路径穿越与不同任务冲突）。
* 写入期检查授权失效、可用空间不足（`insufficient_space`）、偏移溢出、超出 `expected_size` 与顺序约束；异常即中止写入，不会产生误报完成。

## 验证

`libs/core/tests/unit/download_target_test.cpp` 8 项 GTest（`MOB-004` 标签）覆盖：

1. 路径目标随机暂存乱序写入后原子发布，最终字节精确、`.part` 清除。
2. 授权 URI 顺序暂存后由宿主权威发布，附带授权令牌与 URI 一致性。
3. 文件描述符目标走私有暂存，不直接写传入句柄。
4. 不可寻址目标拒绝乱序偏移，发布返回 `incomplete_bytes`，目标不存在，`abort()` 只删暂存。
5. 写入中途授权撤销，后续写入抛 `authorization_revoked`，发布被拒，目标不被触碰。
6. 空间不足抛 `insufficient_space` 且发布被拒。
7. 发布中断（模拟宿主失败）保留 `.part`、不误报完成，随后重试发布成功。
8. `abort()` 不删除已有目标文件（默认 `allow_replace=false` 返回 `target_exists`），缺少权威或 URI 使用默认权威时明确拒绝。

实测 Windows MSVC Ninja Release：`MOB-004` 8/8，连同 `MOB-002` 6/6、`MOB-003` 7/7、`MED-001..MED-012` 93 项与 `SDK-001`/`SDK-010` 5 项共 119/119 通过；`falcon_core_tests` 505/505 通过。

## 诚实边界

本项验证的是目标契约、私有暂存、发布闸门与失败语义的真实文件行为；Android/iOS/HarmonyOS 的真实授权 URI 提交、文件描述符来源与系统空间配额提示仍需平台宿主接线（MOB-011～016）。零字节文件的发布当前被 `empty_staging` 拒绝，若平台需要合法空文件需由宿主显式声明 `expected_size=0` 的特殊策略或在后续迭代加入 `allow_empty` 标志。
