# Falcon 当前能力与验收边界

**源码基线 `ca0e8d74` · 2026-12-27**　[用户入口](README.zh.md) · [架构与愿景](docs/design/architecture.zh.md) · [已完成证据](features.md) · [未完成验收](todo.md)

本页概括仓库实现。可编译、通过专项测试、在某个平台通过真实环境验收和包含在某个发行包中是四种不同结论。安装包以[构建工作流](.github/workflows/nightly-build.yml)和对应提交产物为准。

## 当前可用

| 领域 | 源码能力 | 使用与验收边界 |
|---|---|---|
| 下载与嵌入 | Desktop 本地模式、CLI、Daemon 共用 `Falcon::download`。独立调度、协议会话、事件、快照和预算已有实现 | C++ 消费端见[测试工程](libs/download/tests/consumer/)。当前公共工厂按构建注册内置协议 |
| 协议 | HTTP/HTTPS、FTP/FTPS、SFTP、WebDAV、BT/Magnet、Metalink、迅雷/QQ 旋风/快车包装链接等 | 根构建将 ED2K 和 HLS/DASH 设为可选且默认关闭。相关实现及专项验证见[协议说明](docs/zh/protocols/index.md)与[完成记录](features.md)。插件下载能力不等同于通用媒体播放 |
| 桌面与扩展 | Qt 桌面、本地与远程后端、下载接管、媒体嗅探、资源浏览和搜索 | 交互原型不能替代视觉验收。两后端创建行为和同步仍有差异，见 UI-RD-002、ARCH-019/020 |
| Daemon 与 NAS | 原生 JSON-RPC、WebSocket 通知、可选 SQLite 和 MCP。可按配置启用 [falcon.search](apps/daemon/src/rpc/search_service.cpp) 与 [falcon_search](apps/daemon/src/rpc/mcp_server.cpp) | 任务写入顺序、文件补偿、恢复和停机仍有[复审项](docs/design/architecture-review-2026-12-27.md)。Docker 入口见[部署说明](apps/daemon/docker/README.md) |
| 存储与网盘 | 资源浏览、网盘插件、分享链接处理与搜索 | 存储预设、直链和完整账号操作分别验收。pCloud、Nextcloud 有部分插件实现，七类服务的完整验收见 CLOUD-PLUGIN-ALL-001 |
| 插件分发 | drives C ABI 插件已有签名索引、updater、权限 gate 和本地签名索引安装基础 | 桌面远程目录浏览/点击安装仍待完成；protocol 与 storage 的仓内 C++ provider 不能直接独立下载。见[插件目录设计](docs/design/plugin-marketplace.zh.md) |
| 设备与账号 | 独立 `Falcon::connects`、配对、传输、可选账号与组服务 | 公网跨 NAT、未配对直传、组文件权限和真实设备验收仍开放 |
| 多源与共享 | 可选自托管 swarmd、Daemon 资源公告与查询、整文件校验、分片拉取与恢复 | [共享配置](apps/daemon/src/daemon/config.hpp)和[任务多源开关](libs/core/include/falcon/download_options.hpp)默认关闭。已验证局部字节的跨应用共享与多租户服务另行设计 |

## 尚在规划

- **SDK**　公共应用契约、按实例能力查询与裁剪、通用 C ABI、服务授权及托管私有网络。已有网盘插件 ABI 与通用下载 SDK 的 ABI 范围不同。
- **MOB**　Android、iOS、HarmonyOS 绑定、后台执行、存储授权和真机矩阵。远程伴侣与手机本地下载是两项交付。
- **MED**　播放器随机读取、跳转预取、可共享的可信分块缓存及平台适配。
- **DEVACC**　软件源诊断和只读缓存的收益验证。多镜像并发和私有节点复用依验证结果决定。

## 当前交付条件

现有发布阻塞见 [todo.md](todo.md#发布阻塞) 与 [ARCH](todo.md#架构治理)。候选包必须记录同一提交的跨平台验收结果。版本和发布流程见[发布指南](docs/zh/developer/release.md)，历史成绩按日期查[变更日志](changelog/README.md)。
