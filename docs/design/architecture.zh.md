# Falcon 整体架构

**2026-12-17 · 设计审核稿**　先区分当前构建目标、拟拆分的组件和远期服务。当前构建可查[源码架构总览](../src/architecture/index.md)，独立链接示例见[下载库分层](download-libraries.zh.md)。

**下载和互联各自可用。** 一个应用可以只下载文件，也可以只做设备发现、配对和通信。需要跨设备能力时，由应用或 daemon 同时调用两个库。账号、资源发现和未来结算各自有独立的服务边界。

## 1. 当前代码结构

| 现有位置 | 目前承担的职责 | 目标变化 |
|---|---|---|
| [apps](../../apps) | desktop、cli、daemon、browser_extension、swarmd、accountd | 保持不同入口及服务独立部署，应用选择所需能力 |
| [libs/core](../../libs/core/CMakeLists.txt) | 引擎、任务、队列、线程池、事件、协议注册与接口 | 重新定义任务接口，提取通用调度与轻量契约 |
| [libs/protocols](../../libs/protocols/CMakeLists.txt) | 具体协议、分段、多源、哈希、增量下载，以及设备身份、打洞、配对、设备组和权限 | 将互联移入 connects，分离下载执行与协议适配 |
| [libs/common](../../libs/common/CMakeLists.txt) | RPC 客户端、WebSocket 协议、守护进程管理 | 保持为应用通信与进程工具 |
| [libs/storage](../../libs/storage/CMakeLists.txt)、[libs/drives](../../libs/drives/CMakeLists.txt)、[libs/task_files](../../libs/task_files/CMakeLists.txt) | 存储浏览、网盘与资源搜索、文件回收站 | 按需接入。下载中的临时文件、断点与最终提交单独管理 |

目前内置协议下载需要注册处理器，`Falcon::protocols` 公开链接 `Falcon::core`。仓库尚无 `libs/connects` 目录及独立的 `Falcon::connects` 构建目标。下文为目标架构。

## 2. 目标架构总图

图中箭头表示使用关系。虚线表示按需接入。库之间的编译依赖见第 3 节。

```mermaid
flowchart TB
    UI["桌面端 · CLI · 浏览器扩展"] --> App["应用或 daemon 编排"]
    App --> DL["下载 SDK · Falcon::download"]
    App -.-> Conn["互联 SDK · Falcon::connects"]
    App -.-> Coop["跨设备协作（应用层）"]
    Coop --> Engine["任务引擎 · engine"]
    Coop --> Conn
    DL --> Engine
    DL --> IO["协议与输出适配器 · http / file_io 等"]
    Engine --> Sched["任务调度 · scheduler"]
    Engine --> Transfer["单任务执行 · transfer"]
    Transfer --> API["读写与校验契约 · contracts"]
    IO --> API
    Sched --> API
    Conn --> Peer["设备身份 · 配对 · 通道 · 组与权限"]
    Conn -.-> Relay["会合、打洞与中继服务"]
    App -.-> Sources["内容来源发现 · swarmd / 镜像 / 未来 DHT"]
    App -.-> Account["可选账号 · accountd"]
    App -.-> Future["未来资源市场与激励服务"]
```

本机 SDK 使用者可直接组合库，无需 daemon。浏览器扩展通过宿主入口提交请求。远端任务由目标节点上的执行服务管理，控制端关闭不应导致目标节点停止任务。

## 3. 两个独立 SDK 与共享基础

**首发前允许破坏性重构**。Falcon 定义自己的 JSON-RPC 契约，自行完成下载、调度、校验和写入。内部 API、ABI、插件接口、包名、数据库和断点格式均可重设。公共入口优先提供 scheduler、connects 和 download，内部按职责拆分，无需历史别名。见[库边界](download-libraries.zh.md#5-首发目标边界)。

| 目标 | 负责 | 不应依赖 |
|---|---|---|
| contracts | 轻量公共类型、取消、错误、事件及下载读写契约 | Qt、网络后端、数据库 |
| Falcon::scheduler | 工作项队列、优先级、并发配额、延时重试 | URL、DownloadTask、具体协议 |
| transfer | 单任务范围计划、分片、换源、进度去重和校验协调 | 全局队列、账号、具体设备网络 |
| http 等协议适配器 | 探测、传输、范围读取或协议原生会话 | UI、任务列表和支付服务 |
| file_io | 临时文件、定位写、断点、落盘和提交 | 网络与账号 |
| engine | 任务状态、下载计划、预算和执行器装配 | 具体 HTTP 后端、设备组、钱包 |
| Falcon::download | 组合引擎、默认协议和文件输出，供普通应用直接使用 | connects、账号、发现服务器 |
| Falcon::connects | 设备身份、发现、连接、授权和通用同步 | download、engine、下载协议合集、账号、钱包 |

**依赖约束**　engine 组合 scheduler 与 transfer。transfer 与适配器通过契约交互。connects 自己定义设备身份、会话与通道接口，不引入下载类型。确有复用需求时可共享与业务无关的基础类型。跨设备协作层可同时依赖 engine 和 connects，两个 SDK 不能反向依赖协作层。

### 互联模块内部

统一使用目录 `libs/connects` 和目标 `Falcon::connects`。下表是内部职责划分，无需分别发布十个库。

| 内部模块 | 职责 | 现有实现或缺口 |
|---|---|---|
| identity、devices | 本机身份、设备目录、在线状态 | 从 [device_id](../../libs/protocols/src/net/device_id.cpp) 和设备签名密钥开始迁移。devices 只表示设备管理 |
| discovery、pairing | 发现设备、发出邀请、验证并建立信任 | 复用 [pairing_protocol](../../libs/protocols/src/net/pairing_protocol.cpp)，发现入口仍需统一 |
| transport、nat、relay | 直连、打洞、端口映射、中继回退和通道关闭 | 梳理 [device_channel](../../libs/protocols/src/net/device_channel.cpp)、[peer_punch](../../libs/protocols/src/net/peer_punch.cpp) 和可选网络后端 |
| groups、permissions、sync | 组成员、授权、撤销及状态同步 | 复用[设备组](../../libs/protocols/src/net/device_group.cpp)和[权限同步](../../libs/protocols/src/net/permission_sync.cpp)。下载记录、剪贴板等业务数据由应用决定同步范围 |

配对只建立设备信任。任务控制、目录读取、协助下载和接收文件分别授权。已有无账号设备不因登录被登记到服务器。详见[设备组设计](function-plans/03-devices.zh.md#f09)。

## 4. 模块如何协作

| 场景 | 执行路径 | 权限与结果归属 |
|---|---|---|
| 本机下载 | 应用 → download → 本机协议及文件输出 | 本机引擎维护任务，本机提交文件。账号和互联均可缺席 |
| 两台设备传文件 | 应用 → connects → 对端接收程序 | 收方确认位置和权限。普通传送无需账号或下载引擎 |
| 控制 NAS 下载 | 控制端 → connects → NAS 命令处理 → NAS 引擎 | NAS 授权并创建任务，文件留在 NAS。控制端仅订阅状态 |
| 获取其他节点已有内容 | 来源发现 → 候选源 → transfer → 目标输出 | 候选源需满足读取和校验条件，发现结果不授予访问权 |
| 多设备分片代取（未来） | 目标引擎分配范围 → 协作层通过 connects 发给助手 → 回传数据 | 目标端独占最终写入，校验执行代次和租约。超时重派，迟到结果丢弃。助手不获得完整任务控制权 |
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

## 6. 首发前重构与验收

1. 先定义任务命令、执行事件、状态快照、输出提交和[RPC 对外契约](rpc-contracts.md)。ARCH-004 已完成创建与查询服务提取，继续消除剩余入口重复的业务逻辑。
2. 下载侧重写任务调度和单文件执行接口。互联侧独立提取 connects。直接更新仓库内的消费者和测试，同一能力只保留一个实现入口。
3. 进程内调用与 daemon 使用同一套 Falcon 引擎。验收只装下载、只装互联、同时安装但不登录三种组合。用 Falcon RPC 客户端验证声明支持的方法、字段、错误与事件。
4. 验证新格式自身的暂停、重启、断电恢复与重复提交。开发期旧数据可重新初始化，不自动删除用户文件。设备换号不应改变本次配置的配对关系。
5. 已有多源分片先验证入口与实测收益，再决定默认策略。多设备代取和收益服务分别验收，不进入基础依赖。

