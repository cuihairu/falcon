# 手机端调用片库（移动端访问片库）—— 方案审核与设计边界

状态：**暂缓（deferred）**。先完成桌面版片库的测试验证与真实验收（MLIB-005），移动端片库访问向后安排（todo `MLIB-008`）。本文保留对拟议方案的审核结论、与源码核对后的修正，以及后续立项时的设计边界。

## 一句话结论

手机不保存、不转发 TMDB 令牌。TMDB 授权只跟「执行设备」走；手机变多，增加的是「配对与能力授权」，不是 TMDB 授权。

## 1. 现况基线（已对照源码核实）

| 项 | 事实 | 依据 |
|---|---|---|
| 令牌存储 | 系统凭据库；服务 `Falcon.Desktop`，键 `media.tmdb.read-access-token`；`setInsecureFallback(false)` 禁明文回退 | `apps/desktop/src/services/media_lookup.cpp:45`、`secure_secret_store.cpp:10` |
| 开关 | 配置文件只存 `library/online`、`library/approvedRoots`、`library/automatic`、`library/images`（4 个开关 + 令牌就绪） | `media_lookup.cpp:108-117, 230-237` |
| 查询字段 | 当前只发**标题 + 年份**（`search/movie` 或 `search/tv`，`language=zh-CN`，`include_adult=false`）；季集、外部 ID 是文档允许但尚未实现的字段 | `media_lookup.cpp:353-361` |
| 图片来源 | `image.tmdb.org`，图片请求不带 `Authorization` | `media_lookup.cpp:399, 435` |
| 授权判定 | `denial()` 逐层拒绝：全局开关 → 令牌就绪 → 分库白名单 → 文件可用 → 未锁定 → 未限流；`library_key()` 按最具体目录 | `media_lookup.cpp:148-173` |
| 宿主 | 片库索引/目录/查询只在桌面 Qt 进程内编译：`media_index.cpp`、`media_catalog.cpp`、`media_lookup.cpp` 在 `apps/desktop/src/services`；daemon 无片库 RPC；`GET /web` 控制台无 TMDB/片库设置 | `apps/desktop/CMakeLists.txt`；`web_console_assets.cpp` |
| 受限会话 | M0 未实现；`DeviceCapability` 仅有 `kSync / kFileTransfer / kNasTaskManage / kStorageBrowse` | `docs/design/mobile-android-plan.zh.md`；`libs/connects/include/falcon/connects/device_types.hpp:58-63` |

## 2. 两层授权，不要混为一谈

| 层 | 管什么 | 按谁计数 | 手机增加会变多吗 |
|---|---|---|---|
| TMDB 授权（数据源凭据） | 哪台执行设备持有令牌、允许查询哪些片库 | 执行设备 × 片库 | 不会 |
| 配对授权（访问控制） | 哪台手机能连哪台执行设备、可读片库 / 可触发匹配、何时撤销 | 访问设备 × 执行设备 | 会 |

## 3. 手机端路径

| 路径 | 令牌位置 | 结论 |
|---|---|---|
| A. 令牌留在执行设备（推荐） | 仅桌面 / NAS | 手机通过配对会话只读片库与海报、可下发「在线匹配」，由执行设备按自身授权执行；未授权时诚实提示「请在执行设备开启」 |
| B. 手机发起、桌面确认（推荐，A 的远程入口） | 仍仅在桌面 / NAS | 手机点「配置 TMDB」触发桌面确认与输入；令牌不经过手机内存与配对信道 |
| C. 手机各自存令牌、直连 TMDB | 每部手机 | 不推荐：三端重复输入与吊销、限流和元数据写冲突，违背「凭据由执行设备安全存储」 |
| D. 账号级 OAuth / 服务端代持 | 中央服务器 | 不推荐：TMDB 是读访问令牌而非用户 OAuth 流，Falcon 现有设计不存第三方凭据 |

## 4. 对原方案的修正（与代码事实不符处）

1. **「NAS 端引导到 GET /web 控制台」不成立**：`/web` 控制台没有片库/TMDB 设置页；控制台登录用的是 daemon 的 `rpc.secret`（手机不能持有）；且 NAS daemon 根本没有媒体索引。NAS 路径是独立路线图（索引进 `libs/media` + daemon RPC + 设置界面），首期只做桌面。
2. **「查询只发送标题、年份、季集、外部 ID」**：当前实现只发标题 + 年份（剧集走 `first_air_date_year`）；季集、外部 ID 是实现预留字段。
3. **「三层开关」**：实际是 4 个键（online / approvedRoots / automatic / images）+ 令牌就绪。
4. **「2 台执行设备 → TMDB 授权 2 份」**：当前只有桌面 1 份；NAS 拿到媒体索引与安全凭据存储之前不成立。

## 5. 最大的架构缺口：桌面侧会话谁签

- 配对 / 会话 / 能力门都在 **daemon**（`falcon.pairStart…`、`connects_permission_store`）；片库却在**桌面 Qt 进程**。
- 手机「通过配对会话只读片库」在桌面场景需要一个宿主侧会话端点，二选一：
  - **桌面自带配对会话服务**：复用 `libs/connects` 配对 + 本机 HTTP/WS + 能力门；或
  - **媒体索引下沉 `libs/media`**，由桌面本地 daemon 提供。
- **可用性边界**：桌面不是常驻服务——桌面未启动时手机读不到片库；NAS 常驻但当前没有索引。手机端必须如实显示「执行设备不在线」。

## 6. 落地前置条件（补齐后）

1. **M0 受限会话**（daemon 侧，未实现）：手机只获用户明确授权的设备身份与能力集；不得共享 daemon RPC token；撤销后会话立即失效。
2. **能力集扩展**：`DeviceCapability` 新增片库只读、匹配触发、配置（路径 B 用，配置 ≠ 只读）；如做「播放 / 取回」，另开文件传送或流式能力；同步扩展权限存储与审计；M0 验收加片库能力四态（未配对 / 只读 / 已撤销 / 过期）。
3. **片库 RPC 面**：查询 / 授权状态 / 匹配触发以能力门控暴露给配对会话；使用专用远端 API，不得直接开放全量 `falcon.*` 管理 RPC。
4. **撤权语义**：「立即未授权」需要推送或轮询机制；撤权**不清本地缓存**（已缓存的元数据/海报仍显示，只禁新查询与匹配，与 `media-library.zh.md`「保留本地缓存」一致）。
5. **手机侧数据**：片库索引含完整路径，属本地敏感数据；配对会话是唯一通道；手机缓存加密、可清除，离线快照标时间。
6. **TMDB 署名**：手机端展示 TMDB 数据需带 TMDB 官方署名（桌面关于页已有；TMDB 条款要求展示处署名）。
7. **限流按执行设备计**：每设备一个 key；手机触发的匹配进执行设备同一队列（`media_lookup` 已是单队列 + 429 `Retry-After`）。
8. **路径 B**：「配置 TMDB」须为独立能力，桌面需在解锁状态确认。

## 7. 建议落地顺序（后续立项时）

1. M0（daemon 受限会话 + 能力门）→ 2. 片库 RPC 面（先桌面宿主，明确会话签发方）→ 3. 手机片库只读 + 匹配触发 → 4. 播放/取回（另开能力）→ 5. NAS 媒体索引 + 设置界面（独立阶段）。

## 8. 依据

- [片库与元数据刮削](media-library.zh.md)：凭据由执行设备安全存储、发送字段与隐私约束、保留本地缓存
- [Android 伴侣端实施计划](mobile-android-plan.zh.md)：M0 受限会话要求
- `apps/desktop/src/services/media_lookup.cpp`、`secure_secret_store.cpp`
- `libs/connects/include/falcon/connects/device_types.hpp`
- `todo.md`：MOB-011～018（移动端 SDK）、MLIB-001～007（桌面片库）
