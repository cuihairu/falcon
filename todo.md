# Falcon 未完成待办

[总体架构与愿景](docs/design/architecture.zh.md) · [当前能力](README_CURRENT.md) · [已完成记录](features.md) · [变更日志](changelog/README.md)

本页维护开放事项。验收通过后将对应行和证据移到 `features.md`，保留原编号。部分交付继续留在本页，明确剩余条件。历史编号和依赖可在两份清单中检索。

- **现有产品**　P0 为发布阻塞，P1 为主要能力，P2/P3 为后续增强。先解决任务恢复与状态一致性，再扩大公共 API。外部验收与工程工作可并行。
- **专项规划**　PLUGCAT、SDK、MOB、MED、DEVACC 只在各自范围内排序。专项 P0 仅约束对应能力的首次交付。候选工作未承诺版本、工期或上线日期。
- **状态**　`blocked` 需要外部条件或前置实现，`deferred` 达到触发条件后再评估。静态审查结论需由测试复现或验证。涉及共同能力时只实现一次，各产品分别验收。

## 发布阻塞

- [ ] RELEASE-RC-001 [P0]【blocked：等待相关 CI 通过并产出同一提交的候选包】完成 Linux、Windows、macOS 发布候选验收。覆盖下载与重启续传、浏览器扩展接管、NAS 下载卷及任务记录重启持久化；记录各平台结果。已有单机 Linux、旧 ARM 候选和 NAS 重启验证不替代同提交三平台验收。
- [ ] CLOUD-PLUGIN-ALL-001 [P0]【blocked：各服务 OAuth 应用注册与测试账号】完成 Google Drive、OneDrive/SharePoint、Dropbox、pCloud、MEGA、Yandex Disk、Nextcloud 的原生插件。通过稳定 C ABI 隔离 SDK 和许可证，插件独立构建与加载。每家验收真实 OAuth 或凭据、安全存储、用户与配额、目录与元数据、下载、流式或分片上传、暂停/取消/恢复、删除、移动/复制和分享，覆盖独立 mock 回归与至少一次真实服务。已有 pCloud、Nextcloud 部分链路，不以链接识别或 Alist 转发结案。见[网盘方案](docs/design/international-cloud-drives.zh.md)。

架构 P0 项的验收证据见 [features.md](features.md#架构治理)。

## 架构治理

[复审与验收设计](docs/design/architecture-review-2026-12-27.md) · [前期治理成果](features.md#架构治理)。恢复时序、停机排空、状态写入、RPC 连接治理与排队意图已完成首轮回归。

### P1 业务一致性与查询

### P2 模块治理与扩展


## 跨平台安装包与桌面集成

- [ ] APPIMG-PLUGINS-001r [P2]【blocked：原生 aarch64 设备】真机运行 `scripts/accept_appimage_plugins.py`，验证插件发现、蓝奏云解析、资源搜索、凭据重启读回。已有 nightly 47717967975 的 x86_64 原生和 aarch64 仿真证据见[变更记录](changelog/2026-12.md)，真机仍需单独验收。
- [ ] DMG-008 [P2]【blocked：本机为 Windows，缺少 macOS 图形会话与 DMG 挂载环境】在 macOS 图形会话中留存最终 DMG 首次挂载截图，按普通屏和 Retina 核对背景、卷图标、拖拽方向及文字裁切，随构建记录归档。
- [ ] APPIMG-UI-001 [P2]【blocked：缺少 GNOME/KDE 图形桌面与 AppImage 运行环境】在 GNOME 和 KDE 下验收 AppImage 桌面集成。记录文件管理器、应用菜单、Dock 或任务栏在普通及高 DPI 下的图标截图，注明桌面集成工具及启用状态。
- [ ] WINMSI-002 [P1]【blocked：需要独立干净 Windows 环境；本机缺少 Inno Setup 编译器 ISCC，无法同时验收 EXE/MSI 升级卸载】在独立 Windows 环境执行 MSI 安装、启动、升级和卸载测试。验收升级无重复安装项，卸载后程序文件及快捷方式清理完成，失败时保留安装日志。
- [ ] WINMSI-003 [P2]【blocked：缺少 Inno Setup 编译器与 100/150/200% 缩放安装向导图形截图环境；本机仅具备 WiX CLI 与品牌位图资源】在 100%、150%、200% 缩放下核对 MSI 与 EXE 的品牌图、中文许可页及向导按钮，归档截图并确认无模糊、裁切或重叠。

## 桌面界面

[Qt 桌面体验改进与验收](docs/design/ui-next/qt-ux-plan.zh.md) · [交互原型](docs/design/ui-next/index.html)。先验证原型，再迁移 Qt 并记录验收证据。参见[已完成空状态](docs/design/ui-next/index.html?screen=completed&empty=1)、[Linux 桌面](docs/design/ui-next/linux-desktop.html)、[OpenWrt LuCI](docs/design/ui-next/openwrt.html) 和[飞牛 fnOS](docs/design/ui-next/fnos.html) 的交互演示。

- [ ] UI-RD-002 [P1] 完成桌面 UI 与当前原型的视觉验收。以 `docs/design/ui-next/index.html` 为基准，按[64 项逐屏复核](docs/design/ui-next/qt-visual-audit.zh.md)逐项修复并复测，最终由用户验收。
  - [ ] F-01 上传任务和历史在有记录时保留筛选、搜索，表头与数据列对齐。
  - [ ] F-02 已完成列表的打开目录、复制路径与发布在三档窗口下均能辨认。
  - [ ] F-03 下载空队列提供新建下载和资源搜索，仅筛选无匹配时显示清除筛选。
  - [ ] F-04 偏好设置分类独立滚动，最小窗口下 16 个入口均可完整显示。
  - [ ] F-05 多条带操作的通知叠放时不裁切标题、正文和按钮。
  - [ ] C 视觉验收：在相同窗口尺寸和数据状态下核对下载、云盘、设置等主页面，确认是否接受当前界面及剩余差异。8 种 Linux 桌面（Ubuntu GNOME/GNOME/Plasma/Xfce/MATE/Cinnamon/LXQt/DDE）的状态图标与菜单布局实机核对（`UI-UX-009` 的无托盘退出确认已落地，实机视觉部分并入本项）与 OpenWrt 路由器 / 飞牛 fnOS 实机浏览器验收（`UI-UX-010` 真实链路已对齐）同样依赖对应设备与图形会话。
    - [ ] 统计来源精度：当前 RPC/引擎快照不能拆分 BT peer 与 webseed 的实际字节，也没有按原网站统计的字节字段；统计页已如实显示协议分类和限制说明。原型中的“原站 vs P2P 实际来源字节分布”需等底层提供可核对的计量字段后实现，不能用协议推断替代真实来源流量。
  - [ ] 机器对照轮发现差异 31：好友行在线状态徽标——云端好友现按账号服务端最近 5 分钟的有效会话活动展示真实在线/离线；本地 `LocalStore::Friend` 行仍无 presence 来源，需本地好友与账号身份关联后才能同样展示。云端链路由 accountd `GET /friends` + 会话鉴权心跳提供，覆盖 UI-SOC-001 云端视图。
  - [ ] 机器对照轮发现差异 37：组内设备跨源构成——UI-SOC-003 已让云端组页展示账号服务端的成员及其已绑定设备清单；尚未将这些设备与本机配对设备、NAS 节点合并进原型的「组内设备」同一节，也未按首个组名调整节标题。完整跨源视图仍需协调本地 daemon/NAS 设备来源与云端组 roster，保留为差异。

## 账号、分享与 NAS 联网能力

- [ ] UI-SOC-004 [P2]【blocked：组文件数据面和宿主授权接线】在真实请求中强制执行 files、downloads、dictionary 权限。下载记录与词库已有合并授权回调，仍须由宿主接线账号组权限缓存并验证未授权拒绝及撤销。组文件需覆盖真实读取与传输。
- [ ] UI-SOC-006 [P2]【blocked：分享组服务与实际传输】接通分享组文件、下载记录和词库共享；授权成员可通过实际传输与同步取得数据。

## 设备直连验收

- [ ] DDC-006b [P2]【blocked：测试环境需获准开放 UDP 44100–44110 入站】两台真实设备跨公网 NAT 验收，记录公网候选、打洞成功率、直连和中继路径。同网段验证不替代公网结果。

## 附近设备与局域网发现

[设备方案](docs/design/nearby-devices.zh.md) 的同组找源沿用 P2SP-S3-004 的触发条件。

- [ ] LAN-002 [P1]【blocked：两台未配对真机】在现有可信设备身份与端点校验基础上，验收附近设备临时收件、拒绝、取消、超时与换钥重验。单次接收不新增长期配对权限。
- [ ] LAN-003 [P1]【blocked：证书验证与真机验收】接入 LocalSend 与系统分享。已有发现和 HTTP 发送链路，补 HTTPS 证书固定、接收端、跨通道身份归并、取消状态及 macOS/iOS 本地网络权限验收。验证期间禁止 HTTPS 降级。
- [ ] LAN-004 [P2]【blocked：真实 NAS 与多网卡环境】验证 SMB、WebDAV、SFTP/SSH、AFP 发现、协议预填与认证。失败不保存，存储候选不得获得 Daemon 任务下发权限。

## 可选增强与后续平台

- [ ] vcpkg 阶段 3 [P3]【deferred：需有明确上游化需求】核对 `ports/` 中的 overlay、上游替代方案及维护成本，满足触发条件后再评估。
- [ ] P2SP-S3-004 [P3]【deferred：Stage 3 触发条件未满足】mDNS 局域网发现（Stage 3 deferred：Rendezvous 不可达但同网段场景）。依赖 P2SP-S3-002 且有真实场景需求再启动。
- [ ] P2SP-S3-005 [P3]【deferred：多圈子真实需求未出现】多群组（多圈子隔离发现）。依赖：出现多圈子真实需求。
- [ ] 网盘分享链解析增强 [P2]【deferred：需明确目标网盘与授权方式后立项】按明确的目标网盘与授权方式分别立项（例如百度网盘、阿里云盘、夸克）。
- [ ] EXT-AMO-001 [P2]【blocked：需要 Mozilla 账号和 AMO 审核】将 Firefox 扩展提交至 addons.mozilla.org。需要 Mozilla 账号和 AMO 审核；验收为审核通过并获得可永久安装的签名 XPI。
- [ ] SAFARI-001 [P3]【blocked：Safari 真机与 Apple 开发者证书】已完成转换和无签名构建（run 47697641666），仍需真机接管测试和签名分发。

## 插件目录与按需安装

[设计与交付阶段](docs/design/plugin-marketplace.zh.md)。已有 drives C ABI、签名 manifest/artifact 校验、updater、权限门控和桌面本地索引安装。剩余工作是远程目录产品流程、发布者/信任治理与生命周期验收。统一 package/catalog 流程不合并插件类型 ABI；传输协议和 storage provider 仍需单独接口设计。native 进程内插件的签名和授权提示不构成沙箱。

- [ ] PLUGCAT-006 [P1]【blocked：macOS GitHub Actions runner 长期排队；运行 52624083581（提交 f623e31f）已获 ubuntu-latest 与 windows-latest 两项 publisher-tool 成功证据，macos-latest 仍 queued，待 macOS CI 证据回填后归档】提供发布者打包与校验工具及平台 CI。验证 schema、签名、artifact hash、ABI、依赖、许可、平台/架构和发布说明；为 Windows/Linux/macOS 记录安装、升级、失败恢复、回滚、签名和重启生效结果。

## 公共 SDK 与私有网络规划

[设计与验收](docs/design/sdk-platform.zh.md)。现有 C++ 库已经可嵌入。以下是统一应用契约、模块配置和可选托管服务的增量。先做 SDK-001～008，基于 ARCH-017/019 验证同一用例。SDK-013～019 在开放受管网络前单独验收，不阻塞独立下载。多租户隔离不自动启动 P2SP-S3-005。


## 移动端与跨平台下载 SDK（iOS、Android、HarmonyOS）

目标是让移动端与桌面端复用任务模型、调度和传输核心。下列 P0 仅阻塞移动端 SDK 首次发布。平台支持以对应工具链构建和运行验证为准，分别记录前台、后台、进程重启与远程执行能力。

### P0 共享核心与恢复


### P1 宿主接口、语言绑定与构建

- [ ] MOB-011 [P1]【blocked：本机无 Android SDK/NDK 与 arm64-v8a 真机（见 `docs/design/sdk-platform-matrix.zh.md`）】Android NDK 交叉编译并提供 JNI/Kotlin 示例。构建 arm64-v8a AAR，在 Android 宿主中验证 HTTPS 下载、暂停恢复、回调和资源释放，记录 NDK 与 API 版本。
- [ ] MOB-012 [P1]【blocked：本机无 Xcode、iOS 真机与模拟器】iOS 交叉编译并提供 Swift 接入示例。为真机和模拟器构建 XCFramework，分别验证链接、沙箱下载、任务控制与回调，记录 Xcode 和部署版本。
- [ ] MOB-013 [P1]【blocked：本机无 HarmonyOS SDK/DevEco 与目标设备】HarmonyOS Native C++ 交叉编译并提供 ArkTS 绑定示例。验证 HAR 集成、沙箱下载、异步回调和销毁，记录 SDK、API 版本及目标架构。

### P2 系统后台执行与跨端验收

- [ ] MOB-014 [P2]【blocked：依赖 MOB-011 Android 宿主与真机】Android 后台执行适配。按系统版本与任务类型选择 UIDT、WorkManager 等机制，验证系统停止任务、网络约束变化、通知取消及重新调度后的状态一致性。
- [ ] MOB-015 [P2]【blocked：依赖 MOB-012 iOS 宿主与真机】iOS 接入后台 URLSession。使用稳定会话标识重建关联，验证后台完成、系统重新唤起、临时文件发布与重复回调，单独记录用户强制退出时的系统行为。
- [ ] MOB-016 [P2]【blocked：依赖 MOB-013 HarmonyOS 宿主与真机】HarmonyOS 接入 request.agent。按目标 API 版本验证沙箱与用户文件的前后台限制，覆盖任务查询、暂停恢复、取消、进程重启对账及不支持组合的提示。
- [ ] MOB-018 [P2]【blocked：需要固定移动端真机与功耗测量环境】建立移动端体积与功耗基线并优化。固定设备、网络、文件与协议组合，对比包体积、峰值内存、吞吐、唤醒次数和耗电，记录优化前后数据与回归阈值。

## 媒体与内容分发规划

[媒体方案](docs/design/media-streaming.zh.md)。先验证源站随机读取和完整性，再接播放器。节点协作依赖 SDK-008、SDK-015～018 或等效自建授权能力。移动端适配复用 MOB-006～013。

- [ ] MED-016 [P2]【blocked：本机无 FFmpeg/libavformat 工具链】FFmpeg 适配，验证头尾索引和跳转。
- [ ] MED-017 [P2]【blocked：需要 Android 真机与 Media3 宿主】Android Media3 适配，真机验证读取、取消和关闭。
- [ ] MED-018 [P2]【blocked：需要 iOS 真机与 AVFoundation 宿主】iOS AVFoundation 适配，按格式记录支持范围。
- [ ] MED-019 [P2]【blocked：需要 HarmonyOS 真机与播放器宿主】HarmonyOS 播放器适配，验证宿主生命周期。

## 开发者工具加速探索

[工具矩阵与验证方案](docs/design/developer-acceleration.zh.md)。先验证收益，后续阶段按证据决定是否启动。

- [ ] DEVACC-002 [P3]【deferred：L1 有收益】比较原生热缓存、现有仓库代理及只读缓存，验证并发合并与跨机器出口节省。
- [ ] DEVACC-003 [P3]【deferred：大文件仍受单源限制】已知长度与可信摘要下测试多镜像拉取和整包验证，计算探测、重试与校验成本。
- [ ] DEVACC-004 [P3]【deferred：中心出口仍受限且已获分发授权】在私有 Swarm 比较节点复用、租户隔离、撤销与上传拒绝。
