# 未完成待办

> 本文件只登记尚未完成的工作。已完成事项及其实现经过保留在 `changelog/`，当前产品状态见 [`README_CURRENT.md`](README_CURRENT.md)；不在这里重复存放完成日志、截图或审计报告。
>
> `P0` 为发布阻塞，`P1` 为主要产品能力，`P2/P3` 为后续或按需求触发。带「blocked」的事项须先满足所列外部条件。

## 发布阻塞

- [ ] APPIMG-PLUGINS-001 [P0] 完成 AppImage 运行时插件的发布验收。打包流程已加入 drives 插件及依赖部署、ABI 加载检查；待 Nightly 生成新双架构产物后，在干净系统验证插件发现、资源搜索、凭据重启读回和一个受支持的网盘流程，并记录实际支持的发行版。Ubuntu 22.04 当前受 GLIBC/GLIBCXX 基线限制，未列入支持范围。（2026-12-07 进度：nightly Windows 腿 `C1189` 已修 a4047d4——b8b749d 只守卫了 punch-peer，漏掉同带 POSIX-first `#error` 的 channel-driver，现已并入同一 `if(NOT WIN32)` 块；同夜 linux-arm64 的 AppStream `screenshot-image-not-found` 警告已随 18ce341 把截图迁到 `docs/public/screenshots/` 而过时，linux 腿为 runner shutdown infra。已重派夜构建 47697018780（a4047d4），watcher appimg-plugins-watch 每 20m 轮询；绿后取双架构 AppImage 走包内插件在位核验 + 干净系统验收。（2026-12-07 续：干净系统验收工具已就绪并自校验——`scripts/accept_appimage_plugins.py` 复刻 PluginLoader 发现契约，经稳定 C ABI 走四项验收（插件发现/资源搜索/凭据重启读回/蓝奏云解析），桩宿主只提供分配器与按 URL 应答的 HTTP，无需网络/Qt/exe；在 build-desktop 现有三插件上四项全绿，空插件目录判负（全 FAIL 退出码 1）证不恒绿；nightly AppImage 腿的浅层 entry-point 冒烟已升级为调用该工具，绿产物因此同时证明运行时行为而非仅 `.so` 在位。支持的发行版实态已记入 changelog：双架构 x86_64+aarch64、构建基线 Ubuntu 24.04、依赖已由 `--deploy-deps-only` 打进载荷、无 FUSE 用 `APPIMAGE_EXTRACT_AND_RUN=1`。终验仍等 47697018780 转绿后取产物重跑，未绿不勾。（2026-12-07 续：47697018780 位于 a4047d4、早于 harness 提交 d75abf6，其 Nightly linux 腿虽已跑但不会实际调用验收脚本；已在当前 tip 67a1f85 重派夜构建 47708883816，含 harness 与后续 protocols 系列，绿后方对双架构 AppImage 走包内插件在位 + 干净系统验收。）
  - 2026-12-07 续：run `47697018780` 的 Linux x86_64 Build 被 runner OOM-kill（`cc1plus` 收到 Killed），ARM64 腿完成；Nightly Build 并发已限为 2，需用当前提交重新生成 x86_64 与 ARM64 产物后执行包内验收。
  - 2026-12-07 续：已在当前 tip `471439e`（含 harness `d75abf6` 与 `--parallel 2` 并发上限）跟踪夜构建 `47708947612`；先前派在 `67a1f85`/无并发上限的 run `47708883816`/`47709036553` 已取消以免重复占 runner。绿后取双架构 AppImage 走包内插件在位 + 干净系统验收，未绿不勾。
  - 2026-12-07 续：UI 紧凑窗口截图提交 `a1616c4` 后，为当前 tip 重新触发 Nightly `47709817368`；该 run 产物用于最终双架构包内插件与干净系统验收。
- [ ] RELEASE-RC-001 [P0]【blocked：等待相关 CI 通过并产出同一提交的候选包】完成 Linux、Windows、macOS 发布候选验收。覆盖下载与重启续传、浏览器扩展接管、NAS 下载卷及任务记录重启持久化；记录各平台结果。已有单机 Linux、旧 ARM 候选和 NAS 重启验证不替代同提交三平台验收。

## 桌面界面

- [ ] UI-RD-002 [P1] 完成桌面 UI 与当前原型的用户验收。`docs/design/ui-next/index.html` 是当前视觉基准；生产页面实现与运行状态仍须由用户核对，发现差异继续登记为具体任务，不以主题色或编译通过替代视觉验收。
  - [ ] C 视觉验收：在相同窗口尺寸和数据状态下核对下载、云盘、设置等主页面，确认是否接受当前界面及剩余差异。

## 账号、分享与 NAS 联网能力

> 这些界面目前有本地数据操作，但云端身份、跨设备同步和设备级授权仍依赖服务端接口；本地 CRUD 不视为联网完成。

- [ ] NAS-014 [P1]【blocked：设备组/权限远端链路完成后】从设备组打开 NAS 任务面板。获准设备可查看、暂停、继续和移除该 NAS 任务；未获同步权限的设备请求必须被拒绝。权限判断由 daemon 按设备身份执行，不能依赖当前共享 RPC token。
- [ ] UI-ACC-001 [P2]【blocked：账号服务】接入邮箱验证与首次注册；邮箱重复登录取回同一 Falcon ID，过期、已用或邮箱不匹配的验证码均拒绝。
- [ ] UI-ACC-002 [P2]【blocked：账号会话服务】接通账号会话；两端登录同一账号，退出本机或注销其他会话后对应会话失效。
- [ ] UI-ACC-003 [P2]【blocked：账号资料服务】接通昵称和头像跨端同步；其他设备登录后加载更新资料，并允许导入本机资料。
- [ ] UI-ACC-004 [P2]【blocked：账号设备授权服务】接通账号设备绑定；新设备须经已登录设备确认后才进入账号设备列表。
- [ ] UI-ACC-005 [P2]【blocked：账号设备授权服务】接通账号设备解绑；解绑后该设备失去账号授权，本机下载仍可使用。
- [ ] UI-ACC-006 [P2]【blocked：账号服务与邮件验证】接通绑定邮箱更换；新旧邮箱验证成功才变更，失败或邮箱已占用时保留原绑定。
- [ ] UI-SOC-001 [P2]【blocked：账号身份与好友服务】让好友请求通过账号身份投递，并在多端同步发送、接受、忽略和删除状态；好友关系与设备配对分开管理。
- [ ] UI-SOC-002 [P2]【blocked：账号身份/好友服务与在线传输】接通好友直传；从好友列表选择接收方后走真实文件传输并生成传输记录。
- [ ] UI-SOC-003 [P2]【blocked：账号身份与分享组服务】接通分享组成员与设备管理；邀请、加入、移除后的成员和设备归属在成员端同步。
- [ ] UI-SOC-004 [P2]【blocked：分享组权限服务】接通分享组权限检查；只有授权成员可访问组内文件和同步数据。
- [ ] UI-SOC-005 [P2]【blocked：分享组密钥服务】接通分享组密钥轮换；移除成员后，旧成员不能读取后续组数据。
- [ ] UI-SOC-006 [P2]【blocked：分享组服务与实际传输】接通分享组文件、下载记录和词库共享；授权成员可通过实际传输与同步取得数据。
## 设备直连验收

- [ ] DDC-006b [P2] 完成公网跨 NAT 打洞验收。前置条件：用户在阿里云为 dev 安全组开放一段 UDP 入站端口（例如 `44100-44110/udp`）。之后用两台真设备复测公网候选、直连/中继路径和连接成功率；安全组未开放时保持阻塞，不以同网段结果代替。

## 可选增强与后续平台

- [ ] vcpkg 阶段 3 [P3] 评估 overlay 端口上游化；默认不排期，按对应设计文档 §6 的触发条件启动。
- [ ] P2SP 阶段 3 [P3] 按需求评估动态加入源、mDNS、R3 和多群组；触发条件见对应设计文档 §12/§13。
- [ ] 网盘分享链解析增强 [P2] 按明确的目标网盘与授权方式分别立项（例如百度网盘、阿里云盘、夸克）。
- [ ] EXT-AMO-001 [P2] 将 Firefox 扩展提交至 addons.mozilla.org。需要 Mozilla 账号和 AMO 审核；验收为审核通过并获得可永久安装的签名 XPI。
- [ ] SAFARI-001 [P3] 完成 Safari Web Extension 转换、构建与签名分发。已确认 GitHub macOS runner 有 Xcode 26.6 和 converter，扩展项目转换成功；无签名 app 已在 run `47697641666` 构建成功并上传产物，本地解包确认内嵌一个 Safari Web Extension、bundle ID 前缀匹配且 manifest 在位。仍待 Safari 实机接管（需真机）与 Apple 开发者证书签名。（2026-12-07：此前 `embeddedBinaryValidationUtility` 因 app/appex bundle ID 大小写不匹配报错；b0094f3 已统一为 `io.github.cuihairu.Falcon`，构建及产物结构核验现已通过。）
