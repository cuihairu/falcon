# PLUGCAT-005 插件更新、禁用、卸载与回滚生命周期保护

## 目标与边界

为插件安装后的状态变更提供可审计、可恢复的本地生命周期闸门：检测活动实例/任务与数据依赖，按策略拒绝、等待、取消或要求重启；始终保留上一已验证版本，覆盖中断暂存恢复、重启加载失败与回滚后的实际版本核对；卸载只移除插件自身包文件，绝不删除用户下载与其他插件数据；数据迁移失败时禁止不安全回滚。实现位于 `<falcon/drives/plugin_lifecycle_guard.hpp>` 与 `libs/drives/src/plugin_lifecycle_guard.cpp`，以追加式 FNV-1a 校验日志在进程重启后重建状态。本组件是进程内生命周期原语，不执行真实插件 DLL 加载、进程隔离或跨机状态广播，宿主负责把 `confirm_restart_load()` 与实际加载结果对接。

## 契约

* `PluginVersion{plugin_id, version, sha256, package_path, data_path}`：注册与更新均使用 `market_manifest.hpp` 的 `sha256_file()` 计算真实文件摘要并做小写比对，不匹配返回 `digest_mismatch` / `invalid_plugin_version`。
* `PluginDependencies{active_instances, active_tasks, migration_failed, data_present}` 与 `DependencyPolicy{Deny, Wait, Cancel, RequireRestart}`：存在活动实例或任务时，`Deny` 返回 `active_dependencies`，`Wait` 返回 `dependencies_pending`，`Cancel` 调用取消回调（失败返回 `cancel_failed`，成功设置 `dependencies_cancelled`），`RequireRestart` 允许并置 `requires_restart`；`disable()` / `uninstall()` / `rollback()` 不支持 `RequireRestart`，返回 `requires_restart_not_supported`。`migration_failed=true` 时 `update()` 与 `rollback()` 均返回 `migration_failed_unsafe_rollback`。
* `register_plugin()` 登记初始已验证版本并写 `REGISTER`；`update()` 非重启路径写 `STAGE_COMMIT` 并把当前活动版本保存到 `slot.previous`，重启路径写 `STAGE_BEGIN`、保存 `slot.previous = slot.active` 并设置 `slot.staged` 与 `slot.status = StagedUpdate`，活动版本不变。
* `confirm_restart_load(plugin_id, load_ok, error)` 在重启后核对暂存版本实际加载结果：`load_ok=true` 写 `STAGE_COMMIT`，将暂存版本提升为活动版本；`load_ok=false` 写 `ROLLBACK` 并恢复当前已验证活动版本（无已验证版本时写 `DISABLE` 与 `load_failed_no_previous_version`），正常回滚事件原因为 `restart_load_failed`。暂存版本从未成为活动版本，因此失败路径不得据伪造的 `previous` 切换版本。
* `recover_interrupted_staging(error)` 对所有 `staging_in_progress` 或存在 `staged` 的槽位写 `STAGE_ABORT`，丢弃中断暂存并保留已验证活动版本，记录 `interrupted_staging_discarded`。
* `disable()` / `enable()` / `uninstall()` / `rollback()` 写对应日志并产生有序 `PluginLifecycleEvent`。`uninstall()` 仅删除 `slot.active.package_path` 与 `slot.staged.package_path`，不触碰 `data_path`、用户下载目录或其他插件文件；卸载后槽位状态为 `Uninstalled`、活动/上一/暂存版本清空。
* 追加日志 `plugin-lifecycle.journal` 行格式：
  `V1|<16位十六进制序列>|KIND|<hex(plugin_id)>|<hex(version)>|<hex(sha256)>|<hex(package_path)>|<hex(data_path)>|<status>|<16位十六进制FNV-1a校验>`。
  所有可变文本字段先十六进制编码再以 `|` 拼接以杜绝分隔符伪造；读取时逐行校验序列与 FNV-1a，撕裂尾行被截断后按已提交事件重建状态。`get_slot()`、`events()` 与 `staging_in_progress_count()` 提供实际版本、事件与暂存状态核对。

## 验证

`libs/drives/tests/unit/plugin_lifecycle_guard_test.cpp` 10 项 GTest（`PLUGCAT-005` 标签，独立目标 `falcon_plugin_lifecycle_tests`，不依赖插件 DLL 加载）：

1. 注册必须匹配真实 SHA-256，拒绝空字段与重复 `plugin_id`。
2. 更新保留上一已验证版本并允许回滚到原摘要。
3. 活动依赖按 `Deny` / `Wait` / `Cancel`（含取消失败）分别裁决。
4. `RequireRestart` 暂存更新，重启加载成功后提升并记录上一版本。
5. 重启加载失败恢复已验证版本、状态为 `active` 且事件为 `Rollback` / `restart_load_failed`。
6. 重启加载失败在日志重开后仍恢复已验证版本并持久化。
7. 中断暂存跨重开被发现、丢弃并保留已验证活动版本，之后可正常更新。
8. 禁用、启用、卸载保留用户下载、插件数据与其他插件文件。
9. 数据迁移失败阻止更新与回滚。
10. 撕裂日志尾行截断且已验证版本与上一版本保持完整。

实测 Windows MSVC Ninja Release：`ctest -L PLUGCAT-005` 10/10 通过。

## 诚实边界

日志校验为本地 FNV-1a 非密码学校验，防撕裂与误写但不防本地恶意篡改；事件序列为进程内内存，跨进程审计需在宿主落盘汇总；实际插件加载、ABI 核对与 DLL 卸载由宿主及 PLUGCAT-003 独立 updater 执行。
