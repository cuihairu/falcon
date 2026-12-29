# SDK 实例配置与诊断（SDK-004）

公共接口：`libs/core/include/falcon/instance_config.hpp`（`<falcon/instance_config.hpp>`）。实现位于 `libs/core/src/instance_config.cpp`，在构建提供 `nlohmann_json` 时启用 JSON 解析，否则以 `missing_dependency` 诊断明确拒绝，不静默忽略配置。

## 1. 诊断模型

`validate_instance_config(json_text, capabilities)` 返回 `InstanceConfigValidation`，包含结构化 `ConfigDiagnostic`：`severity`（`Error`/`Warning`）、`code`、`path`（如 `/persistence/mode`）、`message`。`ok()` 仅当没有 `Error`；`errors()` 汇总错误文本。

| code | 含义 |
|---|---|
| `invalid_json` | JSON 语法不合法或根节点不是对象 |
| `unknown_field` | 未知字段（含嵌套对象），带完整路径；不接受静默忽略拼写错误 |
| `invalid_value` | 类型错误、负数、越界或未知枚举值 |
| `conflict` | 跨字段冲突，例如每任务/每主机流数超过全局活跃流上限、低水位高于写缓冲上限、`p2p` 子开关在 `p2p.enabled=false` 时打开 |
| `missing_dependency` | 请求了当前构建或配置不具备的能力，例如未编译的协议、无 SQLite 持久化、无 P2P/媒体支持、启用 P2P 但缺少 `node_id`、SQLite 模式缺少 `path` |

`apply_instance_config()` 先校验再写入 `EngineConfig`：存在任一错误时保持 `out` 不变，并返回 `false`；可选输出参数 `result` 接收完整诊断。校验与写入只涉及 `EngineConfig` 字段（节点 ID、预算、全局限速、日志级别），`persistence`/`network`/`p2p`/`media` 由宿主按校验结果装配对应能力。

## 2. 构建能力契约

`InstanceConfigCapabilities` 描述当前 SDK 二进制的真实编译能力：默认仅 `http`/`https`、`sqlite_persistence=true`、`p2p_enabled=false`、`media_enabled=false`。宿主在最小 HTTP 构建中应传入与构建开关一致的能力集合，避免声明未编译的协议或模块。

## 3. 验证记录（2026-12-29）

* `libs/core/tests/unit/instance_config_test.cpp` 6 项测试：合法配置应用、未知字段路径、预算/开关冲突、构建与运行时缺失依赖、能力开启后的 `node_id` 约束、非法 JSON/数值不污染 `EngineConfig`。`InstanceConfigTest.*` 6/6；`falcon_core_tests` 414/414。
* 新增公共头已加入 `SDK-001` 白名单，安装前缀 11/11 公共头仅凭 `-I<install>/include` 自包含编译通过；`SDK-010` 基线检查 clean。
* `SDK-010|SDK-001|SDK-003|SDK-009|SDK-012|PLUGCAT-001|MOB-001|UI-RD-003|InstanceConfigTest` 共 22/22 通过。
