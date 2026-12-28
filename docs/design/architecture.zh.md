# Falcon 整体架构与产品愿景

**2026-12-27 · 以 `ca0e8d74` 为源码基线**
[产品现状](../../README_CURRENT.md) · [已完成记录](../../features.md) · [未完成工作](../../todo.md) · [运行时风险](architecture-review-2026-12-27.md)

Falcon 的目标是让桌面、命令行、NAS、移动端和第三方应用共享一套可嵌入的数据传输能力。现有 C++ 工厂提供文件下载入口。面向播放器的按需读取、团队制品缓存和托管网络是后续用途，分别验证后再交付。

## 1. 当前代码结构

| 边界 | 已有组件 | 使用限制 |
|---|---|---|
| 应用 | [Desktop](../../apps/desktop/README.md)、[CLI](../../apps/cli/src/main.cpp)、[Daemon](../../apps/daemon/src/main.cpp)、[浏览器扩展](../../apps/browser_extension/README.md) | 桌面本地模式、CLI 和 Daemon 使用下载工厂。远程桌面通过 RPC 控制目标节点，浏览器扩展负责接管和提交。NAS 复用 Daemon |
| 下载入口 | [Falcon::download](../../libs/download/CMakeLists.txt) | C++17 工厂装配当前构建的协议。应用仍会直接使用部分底层类型和服务，完整的跨产品公共契约待收敛 |
| 执行 | [core](../../libs/core/CMakeLists.txt)、[protocols](../../libs/protocols/CMakeLists.txt)、[scheduler](../../libs/scheduler/CMakeLists.txt) | core 持有任务和协议接口，scheduler 调度工作项，协议实现创建传输会话。调度与传输各有并发预算 |
| 设备 | [connects](../../libs/connects/CMakeLists.txt) | 独立的身份、发现、配对、通道、权限与协作契约。应用组合下载和互联，下载库不强制链接该库 |
| 业务扩展 | [storage](../../libs/storage/CMakeLists.txt)、[drives](../../libs/drives/CMakeLists.txt)、[task_files](../../libs/task_files/CMakeLists.txt)、[common](../../libs/common/CMakeLists.txt) | 资源浏览、网盘插件、任务文件操作、RPC 客户端与服务公共设施各有独立边界。网盘插件 C ABI 仅适用于该插件体系。[远程插件目录与点击安装](plugin-marketplace.zh.md)仍在规划中 |
| 可选服务 | [swarmd](../../apps/swarmd/docker/README.md)、[accountd](../../apps/accountd/docker/README.md) | 分别提供会合与中继、账号与协作关系。普通下载无须连接这些服务。自托管节点注册不等于多租户 SDK 授权 |

## 2. 目标架构总图

图中实线表示已有主要调用路径，虚线表示提案。方框按职责分组，不代表每项均有对应安装包。

```mermaid
flowchart TB
    desktop[Desktop 本地 / CLI / Daemon] --> download[下载工厂 Falcon::download]
    remote[Desktop 远程 / 扩展] --> rpc[Daemon RPC]
    rpc --> daemon[任务应用服务及现有分发器]
    daemon --> engine[DownloadEngine / TaskManager]
    download --> engine
    engine --> scheduler[独立 Scheduler]
    engine --> sessions[协议注册与 TransferSession]
    daemon --> db[可选 SQLite 与恢复服务]
    daemon --> swarm[可选 Swarm 查询与公告]
    devices[设备业务] --> connects[Falcon::connects]
    mobile[移动端 / 第三方应用] -.-> api[统一应用契约与语言绑定]
    desktop -.-> api
    api -.-> download
    api -.-> system[系统后台执行]
    api -.-> rpc
    api -.-> stream[按需读取与分块缓存]
    stream -.-> sessions
    stream -.-> swarm
```

## 3. 公共 SDK 与可选能力（目标设计）

- **自有应用优先检验公共接口。** 让本地和远程操作使用相同的创建、控制、查询和恢复语义。先以独立 CMake 工程验证普通下载，再开展 C ABI 和语言绑定。已经可用的[下载库](download-libraries.zh.md)与规划中的[SDK 平台](sdk-platform.zh.md)分别维护。
- **只启动选择的功能。** 构建时裁剪依赖，实例按配置启用，任务只能进一步收窄权限。普通下载无需账号、云端许可证或节点上传。运行时关闭的模块应停止其网络活动。
- **区分读取与分发。** 资源发现、访问、公告和上传分别授权。可信摘要可判定内容是否一致，不能授予分享权限。企业可自建服务，官方托管网络按独立项目评估。
- **支持不同的执行宿主。** 原生会话在当前进程运行。系统后台代理和远程 Daemon 需要独立任务标识、重启对账、能力查询和存储目标适配。首期[Android 伴侣端](mobile-android-plan.zh.md)控制远端任务，本机后台下载另行验收。

## 4. 模块如何协作

下表描述场景分工。当前桌面控制 NAS 可直接走 Daemon RPC。经 connects 授权委托、好友分享和多设备代取按各自专项验收。

| 场景 | 执行路径 | 权限与结果归属 |
|---|---|---|
| 本机下载 | 应用 → download → 本机协议及文件输出 | 本机引擎维护任务，本机提交文件。账号和互联均可缺席 |
| 两台设备传文件 | 应用 → connects → 对端接收程序 | 收方确认位置和权限。普通传送无需账号或下载引擎 |
| 控制 NAS 下载 | 控制端 → connects → NAS 命令处理 → NAS 引擎 | NAS 授权并创建任务，文件留在 NAS。控制端仅订阅状态 |
| 获取其他节点已有内容 | 来源发现 → 候选源 → transfer → 目标输出 | 候选源需满足读取和校验条件，发现结果不授予访问权 |
| 多设备分片代取（已有实验，产品接入待验证） | 目标引擎分配范围 → 协作层通过 connects 发给助手 → 回传数据 | 目标端独占最终写入，校验执行代次和租约。超时重派，迟到结果丢弃。助手不获得完整任务控制权 |
| 好友分享 | accountd 确认关系与邀请 → 双方接受 → 传输通道 | 好友身份不产生设备组权限。账号服务无需托管文件 |

**能力边界**　切换设备只改变操作目标。代取只委托部分字节。任务接力需要完整交接执行权、断点与输出位置，另行设计。三者不能使用同一个“切换设备”动作隐式触发。

## 5. 服务、数据与未来扩展

| 边界 | 权威数据 | 不可用时 |
|---|---|---|
| 下载目标节点 | 任务状态、文件、已验证范围、断点和提交结果 | 控制端提示离线，禁止把远端命令重发给本机 |
| 互联与设备组 | 本机密钥、配对、成员状态、目标授权 | 保留本机功能；中继不可用时仍可尝试可达的直连 |
| 内容发现 | 可选来源及有效期 | 在原源仍可用且获准时回退原源。设备发现与内容发现分别处理 |
| accountd | 邮箱登录、资料、会话、好友、分享组和显式绑定 | 隐藏未登录入口，已配对设备与本机任务照常运行 |
| 未来激励服务 | 收益地址授权、报价、交付凭证与结算 | 停止付费渠道，不影响免费的已授权路径 |

PCDN 可复用来源发现和传输，缓存配额、主动上传与计费单独启用。IPFS 读取走内容解析和块校验；长期存储承诺、复制证明和争议处理由独立服务承担。首版无需建立钱包字段或采集可结算流量。

## 6. 演进顺序和交付条件

| 顺序 | 目标 | 交付前要证明 |
|---|---|---|
| 1 · 稳定核心 | [ARCH](architecture-review-2026-12-27.md) 统一任务状态、事件顺序、恢复与停机 | 快速完成、排队恢复、迟到事件与慢客户端不造成状态回退或关机挂起 |
| 2 · SDK 基础 | [SDK](sdk-platform.zh.md) 明确公共入口、依赖裁剪和模块开关 | 独立宿主不依赖应用目录。禁用的模块没有后台活动。本地与远程在同一用例下返回一致结果 |
| 3 · 端侧扩展 | [MOB](../../todo.md#移动端与跨平台下载-sdkiosandroidharmonyos) 验证 Android、iOS、HarmonyOS | 分别报告构建、绑定、前台、后台、授权文件和真机恢复，不能用桌面测试替代 |
| 4 · 按场景验证 | [MED 媒体读取](media-streaming.zh.md) 与 [DEVACC 工具加速](developer-acceleration.zh.md) | 对比播放首帧、跳转和冷暖缓存收益。工具诊断和单机点播可以独立验证，不要求先部署 Swarm |
| 5 · 可选托管 | 应用注册、短期授权、隔离、撤销与私有分发 | 控制面和数据面都执行权限检查，按用户和内容授权限制上传，离线时仍可使用独立下载 |

顺序表达依赖关系。独立验证可并行，专项上线条件仅约束对应模块。正式任务、阻塞条件与验收进度统一维护在 [todo.md](../../todo.md)，不按设计稿推定交付。
