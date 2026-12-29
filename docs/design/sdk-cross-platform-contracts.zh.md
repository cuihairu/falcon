# MOB-017 跨平台 SDK 契约测试

## 目标

三端复用同一组与后端实现无关的 SDK 契约用例，按后端真实能力区分「通过 / 不支持 / 未验证 / 失败」，并且**没有可归属的执行证据时禁止标记通过**。桌面端、Android、iOS、HarmonyOS 的结果分别记录，保留真机与模拟器来源，不以桌面通过推断移动端通过。

## 共享契约用例

`libs/core/include/falcon/sdk_contract_suite.hpp` 中的 `sdk_contract_cases()` 定义 7 条后端中立用例：

| 用例 ID | 契约 | 所需后端能力 |
| --- | --- | --- |
| `MOB017.CREATE_WITHOUT_START` | 创建任务但不立即启动传输 | `task.create_deferred` |
| `MOB017.CANCEL_BEFORE_START` | 取消已创建但未启动的任务，零副作用 | `task.cancel_deferred` |
| `MOB017.CHECKPOINT_RESUME` | 进程重启后从持久化检查点恢复 | `task.checkpoint_resume` |
| `MOB017.STALE_EVENTS` | 忽略携带过期 generation / session 的事件 | `events.generation_filter` |
| `MOB017.AUTH_EXPIRED` | 授权在传输中失效时 fail closed | `auth.expiry_check` |
| `MOB017.CALLBACK_DESTROYED` | 回调消费对象销毁后安全拆毁 | `callbacks.lifetime_guard` |
| `MOB017.RESOURCE_RELEASE` | 完成与取消时确定性释放句柄、套接字与临时文件 | `resources.deterministic_release` |

## 状态语义

* `pass`：已在对应平台真实执行并留存可归属证据。
* `unsupported`：后端明确不具备该能力，必须填写 `reason_code`，不得附带 `evidence`。
* `untested`：尚未在该平台执行，不得附带 `reason_code` 或 `evidence`；新矩阵中所有平台默认均为 `untested`。
* `failed`：已执行但契约不满足，必须填写 `reason_code`，不得附带 `evidence`。

### 证据格式

`evidence` 必须采用 `<source>:<run-identifier>` 形式，`source` 仅允许：

* `device:<id>`：真机执行记录；
* `simulator:<id>`：模拟器 / 仿真器执行记录；
* `ci:<id>`：带可复现构建与测试标识的 CI 或本地自动化执行记录。

`run-identifier` 至少 4 个字符且同时包含字母和数字，禁止 `assumed`、`pass`、`ok` 等空泛占位文本。`SdkContractMatrix::record()` 与 `validate_sdk_contract_json()` 均强制该规则，因此「按桌面结果推断移动端通过」无法写入合法矩阵。

## 序列化与守卫

`SdkContractMatrix::export_json()` 输出 `schema_version: 1`、完整用例定义与已记录结果。`validate_sdk_contract_json()` 使用内置严格 JSON 解析器校验：

* 根对象仅允许 `schema_version`、`cases`、`results`，且三者必需；
* 用例定义必须覆盖全部 7 条用例且无重复；
* 平台、状态、用例 ID 必须属于受支持集合；
* 禁止重复 `(platform, case_id)`、未知字段、重复对象键、尾部垃圾与非字符串字段类型；
* 结果状态与 `reason_code` / `evidence` 的一致性规则同上。

实现不依赖外部 JSON 库，`falcon_core` 在缺少 `nlohmann_json` 时同样可用。

## 当前证据边界

本提交仅落地共享契约定义、矩阵与校验守卫，以及桌面端单元测试 `falcon_sdk_contract_tests`。Android、iOS、HarmonyOS 真机与模拟器尚未执行，矩阵中对应结果保持 `untested`；后续需在 `MOB-013`～`MOB-016` 适配器落地后，以 `device:` / `simulator:` 证据逐项回填，不得以本文件代替平台执行结果。
