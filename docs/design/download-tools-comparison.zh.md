# 下载工具特色功能对照与 Falcon 设计建议

2026-12-31 · 16 款工具 · 依据产品官网、帮助中心和项目仓库整理。产品名称链接到对应资料。未安装全部产品做横向测速，未核验各地区会员权益和不同版本的全部功能。

**如果只选三个流程做原型，优先看 IDM 的失效链接恢复、JDownloader 的批量整理、迅雷的远程下发。** 它们分别解决大文件下载到一半失效、一次粘贴几十个链接难以整理、手机发起后不知道文件存到了哪台设备的问题。

## 桌面下载与浏览器接管

| 工具 | 特色功能 | 值得观察的操作 | Falcon 可借鉴的设计 |
| --- | --- | --- | --- |
| [MiDM](https://github.com/Mubin8942/MiDM) | Windows 项目。动态分段、分片持久化与实时进度。空闲连接可接手剩余工作量最大的分段的一部分。 | 一个分段明显落后时，观察已完成的连接如何重新分工。 | 在文件详情里展示分段进度、有效连接和重试原因，主列表只留总进度。 |
| [IDM](https://www.internetdownloadmanager.com/) | 浏览器接管、选中多条链接下载、动态分段、定时队列和分类。支持[刷新下载地址](https://www.internetdownloadmanager.com/register/new_faq/sites2_3.html)及[按规则抓取站点](https://www.internetdownloadmanager.com/support/idm-grabber/grabber_wizard.html)。 | 临时地址失效后，从原任务返回来源页面，重新取得地址再尝试续传。 | 失败任务直接给出「刷新地址」。替换前检查资源是否一致，不能确认时保留旧数据并提示另建任务。 |
| [迅雷](https://pc.xunlei.com/) | BT、磁力、ed2k 等下载入口，与链接播放、云盘播放、在线解压并列。[远程下载](https://pc.xunlei.com/remote_download/)支持从手机管理电脑或 NAS。 | 手机添加任务后，在执行设备上查看文件。电脑端需开机联网并登录，跨网可经云端中转。 | 新建任务明确区分「在哪下载」「存在哪里」。回执显示实际执行端、保存目录和能否远程打开。 |
| [Free Download Manager](https://www.freedownloadmanager.org/features.htm) | 并行连接、断点续传、BT、文件整理、计划任务、媒体预览和流量控制。支持从 Android 发起远程下载。 | 一边下载一边浏览时调整流量分配，减少对其他应用的影响。 | 增加一键临时限速和自动恢复时间，展示当前生效范围。 |
| [Neat Download Manager](https://www.neatdownloadmanager.com/index.php/en/) | 下载进行中可调整带宽上限和最大连接数。支持代理认证、浏览器扩展和 HLS 分段合并。 | 不删除任务即可改变连接数或限速，观察实际生效值。 | 在任务详情就地调整网络参数，显示服务器或协议施加的限制。 |
| [AB Download Manager](https://github.com/amir1376/ab-download-manager) | 桌面队列、计划调度与浏览器扩展。 | 从网页添加任务，按队列安排执行时间。 | 新建下载提供「立即」「排队」「按计划」，列表显示下次启动时间与等待原因。 |
| [JDownloader 2](https://jdownloader.org/knowledge/wiki/glossary/linkgrabber) | LinkGrabber 从文本提取链接并筛选、排序、分包。[Packagizer](https://support.jdownloader.org/knowledgebase/article/what-is-the-packagizer)可按规则修改文件名和目录，支持测试规则，对新加入的链接生效。 | 把混有说明、链接的整段文字粘进去，先整理文件包，再确认下载。 | 增加批量预览，显示重复项、无效项、命名规则和最终路径，允许逐项取消。 |
| [Motrix](https://motrix.app/zh/features/) | 同一视图管理 HTTP、FTP、BT、磁力与 Metalink。支持管理 Tracker 来源，通过插件扩展命名和链接解析。 | 普通下载与 BT 同列，进入任务后再管理协议特有信息。 | 保持卡片和列表常用操作一致，Tracker、节点、分片等只在相关任务展示。 |
| [Gopeed](https://github.com/GopeedLab/gopeed) | 桌面、移动与 Web 界面。覆盖 HTTP、FTP 目录、HLS 点播合并、BT、磁力和 ed2k，支持 BT 选文件、分片统计和做种限制。 | 提交一个目录或多文件任务，确定下载范围和完成后的行为。 | 各端共享任务选项。执行节点不支持某项能力时，在提交前解释具体限制。 |

MiDM 按作者公开的 [Modern Internet Download Manager](https://mubin-devops.pro.bd/projects) 项目识别，和 Internet Download Manager 分列。MiDM 路线图中的浏览器扩展、调度等未作为已交付功能统计。

## BT、长期做种与 NAS

| 工具 | 特色功能 | 值得观察的操作 | Falcon 可借鉴的设计 |
| --- | --- | --- | --- |
| [qBittorrent](https://www.qbittorrent.org/) | 多站点搜索、RSS 过滤规则、种子内文件选择与优先级、顺序下载、带宽计划。 | 订阅更新时只匹配指定条目，下载前对种子内文件分别设定优先级。 | 资源搜索结果可保存成订阅。规则先给出匹配预览、去重依据和预计占用。 |
| [比特彗星 BitComet](https://www.bitcomet.com/cn/features) | 长效种子、跨协议查找来源、多镜像、视频预览和磁盘缓存。 | 同一任务有多个候选源时，观察实际连接来源和完成情况。 | 在来源面板分别显示候选、连接中、传输中和校验失败。只有真实字节计量才能计算贡献比例。 |
| [Transmission](https://transmissionbt.com/about/) | 轻量 BT 客户端。支持监控目录、Web 管理和限速，macOS 与 GTK 界面遵循各自平台习惯。 | 把种子放入监控目录，之后从浏览器管理任务。 | 让 daemon 在指定目录接收种子。桌面端沿用系统菜单和托盘习惯，减少常驻配置项。 |
| [群晖 Download Station](https://kb.synology.com/en-us/DSM/help/DownloadStation/download_setup) | NAS 端监控目录自动接收 torrent 与 NZB，支持 RSS 更新间隔、共享比和做种时间设置。 | 电脑离线后由 NAS 继续接收和处理任务，按条件停止做种。 | NAS 向导集中确认保存卷、目录权限、剩余空间、上传额度和做种停止条件。 |

## 命令行、自动化与媒体

| 工具 | 特色功能 | 值得观察的操作 | Falcon 可借鉴的设计 |
| --- | --- | --- | --- |
| [aria2](https://aria2.github.io/) | 多来源、多协议、Metalink、BT 文件选择，以及基于 HTTP 或 WebSocket 的 JSON-RPC 控制。 | 由外部界面控制后台下载进程，客户端断开后重新读取任务状态。 | 桌面、CLI、Web 复用任务 ID、选项与错误信息。断开前端与停止任务分开处理。 |
| [Axel](https://github.com/axel-download-accelerator/axel) | 轻量命令行下载器，可对单个文件建立多条连接，并在多个服务器之间分配负载。 | 给同一份发布包指定多个镜像，观察慢源对总耗时的影响。 | CLI 接收一组镜像并报告各源速率、失败次数和最终校验结果。 |
| [yt-dlp](https://github.com/yt-dlp/yt-dlp#format-selection) | 可按条件选择媒体格式，用[输出模板](https://github.com/yt-dlp/yt-dlp/wiki/FAQ)指定文件名和保存目录。 | 对有权下载的媒体，选择格式后预览最终文件名与目录。 | 资源嗅探先列清晰度、音轨、容器及是否需要合并，提交前提示执行端缺少的组件。 |

## Falcon 应先验证什么

查看[11 项功能的实现与计划覆盖](download-tools-coverage.zh.md)，逐项区分已有实现、设计方案和待补能力。

以下是产品建议，优先级按用户遇到问题后的恢复成本和现有能力可复用程度排列。当前能力以 [Falcon 现状](../../README_CURRENT.md) 为准。这里没有新增排期，也没有把第三方服务算作 Falcon 自带能力。

| 建议顺序 | 流程与参考产品 | 在 Falcon 中的入口 | 可操作的验收样例 |
| --- | --- | --- | --- |
| 1 | 失效地址恢复 · IDM | [下载任务与重新下载](function-plans/01-download.zh.md#f03) | 下载到一半让临时地址过期。新地址指向同一内容且支持续传时保留进度，内容变化时不拼接旧文件。 |
| 2 | 批量预览与规则整理 · JDownloader | [资源嗅探](browser-media-sniffer.zh.md)与新建下载 | 粘贴 10 条输入，其中 2 条重复、1 条无效。预览解释剔除原因，确认后只创建 7 个任务。 |
| 3 | 本机或 NAS 执行 · 迅雷、群晖 | [我的设备与远程下载](function-plans/04-nas.zh.md#f14) | 选 NAS 后显示其目录和容量。设备离线时提示未送达，不静默改存本机。恢复后重复提交不产生第二个任务。 |
| 4 | 慢源诊断 · MiDM、aria2、比特彗星 | [多源分片](p2sp-segmented-pull.md)与文件详情 | 一个镜像变慢，另一个限流。能看出实际来源、分段重分配和退避原因，最终文件校验一致。 |
| 5 | 自动下载 · qBittorrent、Transmission、AB | 资源搜索、计划队列与 daemon | 相同订阅重复刷新只建一次任务。命名冲突、空间不足和计划暂停都能查到具体原因。 |
| 6 | 手动与自动做种 · Gopeed、群晖 | 上传任务、已完成与偏好设置 | 明确区分暂停、停止做种与删除文件。达到份额或时长上限后，历史里显示实际停止原因。 |

### 三个容易混淆的概念

- **多连接与多来源**　同一服务器分段下载和多个独立镜像协同需要分开统计。连接数多不保证速度更高。
- **本地预览、云端播放与远程下载**　预览依赖本地已取得的数据，云端播放依赖服务端，远程下载要由目标设备接收并执行。三者分别显示状态与失败原因。
- **资源搜索与资源嗅探**　搜索主动查询站点或订阅，嗅探整理当前页面已加载的候选资源。保留两个主菜单，共用预览、去重与建任务流程。
