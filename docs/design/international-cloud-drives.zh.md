# 国外网盘接入调研

更新时间：2026-12-21

## 实现目标

本文调研结论已经转为完整实现目标。后续网盘接入必须达到真实原生插件能力，
包括认证、浏览、下载、上传、恢复、文件操作和分享。链接识别、页面标题读取、
Alist 转发或返回“需要使用官方客户端”的提示都只算兼容层，不算该网盘完成。

总任务登记为 `CLOUD-PLUGIN-ALL-001`，每个厂商单独提交、单独测试和单独验收。

## 结论

国外网盘很少提供维护中的官方 C++ SDK。主流服务通常提供 OAuth 2.0 加 REST/JSON 接口，桌面 C++ 客户端可以直接使用 Falcon 已有的 libcurl、JSON 和本地凭据存储实现。MEGA 是目前最适合单独评估 C++ SDK 的服务，Nextcloud 适合通过通用 WebDAV 适配器接入。

## 服务对比

| 服务 | 官方 C++ SDK | HTTP/curl 接入 | 主要能力 | Falcon 建议 |
| --- | --- | --- | --- | --- |
| Google Drive | 官方当前客户端库列表没有 C++，早期 C++ client library 文档仍可见 | 支持，Drive API 是 HTTP + JSON | OAuth、目录、搜索、分享、断点上传、下载、变更通知 | P1，优先 REST 适配器 |
| OneDrive / SharePoint | 没有面向 OneDrive 的官方 C++ SDK | 支持，通过 Microsoft Graph | OAuth、个人盘、企业盘、SharePoint、分片上传、delta 同步、共享链接 | P1，优先 REST 适配器 |
| Dropbox | 官方 SDK 提供 Swift、.NET、Java、JavaScript、Objective-C、Python，没有 C++ | 支持，Dropbox API v2 有完整 HTTP 文档 | OAuth、文件树、上传会话、下载、共享链接、webhook | P1，优先 REST 适配器 |
| pCloud | 官方文档提供 HTTP/JSON 和二进制协议，没有需要引入的 C++ SDK | 支持，接口按方法调用，支持 OAuth 2.0 和 multipart 上传 | 文件树、上传、下载、分享、美国/欧洲数据中心 | P2，适合作为轻量 REST 插件 |
| MEGA | 有官方 MEGA C++ SDK，支持 Windows、Linux、macOS 等平台 | 可通过官方 SDK 或 MEGA 客户端工具，不建议自行逆向 HTTP 协议 | 端到端加密、文件树、同步、分享、版本和密钥管理 | P2，单独评估 SDK 体积、许可证和构建成本 |
| Nextcloud | 没有必要引入厂商 C++ SDK | 支持标准 WebDAV，curl 可直接执行 GET、PUT、PROPFIND、MKCOL、MOVE | 自建网盘、目录、文件、公共分享、应用密码 | P1，优先通用 WebDAV 适配器 |
| Yandex Disk | 官方 SDK 主要覆盖 Java 和 Swift，未提供官方 C++ SDK | 支持 REST + OAuth，接口可由 curl 调用 | 文件、目录、上传、下载、分享 | P2，单独处理地域和条款要求 |
| Box | 官方维护 SDK 主要为 Java、.NET、Python、Node、iOS，未提供 C++ SDK | 支持 REST API | 企业文件、上传、共享、搜索、协作 | P3，企业用户有明确需求时接入 |
| Proton Drive | 官方已提供 Drive SDK 和 CLI，但当前公开文档没有确认 C++ 接口形态 | 不建议直接调用未承诺稳定性的内部 HTTP 接口 | 端到端加密、文件、分享、同步 | 观察，先确认 SDK 语言、许可证和公开稳定性 |

## 最适合用 curl 封装的服务

### Google Drive

Google Drive API 使用 HTTP 和 JSON。大文件使用 resumable upload，先建立上传会话，再以 PUT 分块上传，失败后可以查询服务端状态并继续。需要 OAuth 2.0，并且 `drive`、`drive.file` 等 scope 的审核限制不同。

### OneDrive

OneDrive 和 SharePoint 统一走 Microsoft Graph。普通文件可以直接下载或上传，大文件使用 upload session。增量同步使用 delta API，适合 Falcon 的远程目录缓存。登录流程需要 Microsoft identity platform 的 OAuth 2.0，企业租户还要处理管理员同意和权限范围。

### Dropbox

Dropbox API v2 直接提供 HTTP 文档。小文件可直接上传，大文件使用 upload session。文件、分享链接、搜索和 webhook 都有对应接口。Dropbox 官方明确建议没有对应语言 SDK 时使用 HTTP 文档，因此 C++ + libcurl 是合理路径。

### pCloud

pCloud API 按方法名调用，支持 HTTP/JSON。上传接口支持 multipart/form-data，也支持断点相关参数。需要根据用户账号所在区域选择 `api.pcloud.com` 或 `eapi.pcloud.com`，不能把主机写死成一个地址。

### Nextcloud

Nextcloud 是最适合做通用协议适配的服务。WebDAV 的目录和文件操作使用稳定的 HTTP 方法，应用密码可以替代账号密码。它还支持公共分享的 WebDAV 地址。Falcon 可以复用现有 HTTP 传输、认证、断点和输出提交逻辑，新增目录枚举和 XML `207 Multi-Status` 解析。

Falcon 已有 WebDAV 浏览器，因此 Nextcloud 直连预设已接入。连接地址格式为：

`https://<host>/remote.php/dav/files/<username>`

用户名和应用密码通过 WebDAV 鉴权传递，密码不应写入 URL。

## 不建议直接用 curl 的服务

- MEGA 的端到端加密、密钥树和节点模型由官方 SDK 处理。自行拼接接口会重复实现加密协议，后续兼容性和安全审计成本很高。
- Proton Drive 的公开 SDK 形态仍需确认。现阶段应使用官方 SDK 或 CLI 做能力验证，不要根据网页请求逆向私有接口。
- Sync.com 没有公开的第三方 API，不能作为正式插件目标。只能通过官方桌面客户端或用户导出的文件工作。

## Falcon 的统一接入方式

建议保留 `libs/storage` 的资源浏览接口和 `libs/drives` 的分享链解析接口，新增一个 HTTP 云存储驱动层。各厂商驱动只负责以下内容：

1. OAuth 登录和刷新令牌
2. 目录列表和文件元数据映射
3. 下载 URL 或流式下载
4. resumable upload 或分块上传
5. 分享链接创建和解析
6. 变更令牌、webhook 或定时增量同步

公共层统一处理：

- libcurl 连接、超时、代理、TLS 和重试
- Qt 或 nlohmann JSON 的错误解析
- `QIODevice` / 文件流上传，禁止 `readAll()` 读取整个大文件
- 断点状态、ETag、Range 和服务端 upload session
- OAuth token 的系统安全存储
- 限速、取消、暂停和输出原子提交

每个驱动都不应把 access token 放在 URL 查询参数中。优先使用 `Authorization: Bearer`，对 pCloud 等特殊接口也应在日志中屏蔽 token。

## 插件市场也需要实现

插件市场是独立的产品能力，不能只做一个下载按钮。它至少需要提供：

- 插件索引和分类
- 发布者签名与内置公钥校验
- ABI、Falcon 版本、操作系统和架构兼容性检查
- 许可证和权限展示
- 下载、安装、禁用、卸载、更新和回滚
- 插件包 SHA-256 校验、失败日志和撤销状态

插件安装采用独立 updater 进程。主程序下载到临时目录并完成签名校验后，
由 updater 原子替换 staged 目录。新插件在下次启动加载，保留上一版本用于
失败回滚。插件不能在下载结束后直接注入当前进程。

推荐的 manifest 至少包含 `id`、`version`、`abi`、`platforms`、`license`、
`permissions`、`publisher`、`sha256` 和 `signature`。权限应明确区分网络、
云端凭据、文件读取和文件写入。市场签名使用发布者密钥，包哈希只负责完整性。

当前仓库已经有 `PluginLoader` 和稳定 C ABI，但还没有插件索引服务、签名
验证、updater、权限界面和回滚机制，因此插件市场仍属于待实现功能。

## 推荐落地顺序

1. Nextcloud WebDAV，协议稳定，适合先验证通用远程目录和流式上传。
2. Google Drive，用户覆盖面大，resumable upload 和 OAuth 文档完整。
3. OneDrive / SharePoint，企业场景价值高，delta 同步适合远程任务记录。
4. Dropbox，HTTP API 清晰，分享链接和 webhook 能力完整。
5. pCloud，接口简单，作为轻量厂商插件接入。
6. MEGA，单独建立 SDK 构建和许可证评估，不与通用 REST 驱动混在同一实现中。

## 官方资料

- [Google Drive API client libraries](https://developers.google.com/workspace/drive/api/guides/downloads)
- [Google Drive resumable upload](https://developers.google.com/workspace/drive/api/guides/manage-uploads)
- [Microsoft OneDrive developer platform](https://learn.microsoft.com/en-us/onedrive/developer/)
- [Microsoft Graph OneDrive overview](https://learn.microsoft.com/en-us/graph/onedrive-concept-overview)
- [Dropbox developer platform](https://www.dropbox.com/developers)
- [Dropbox HTTP API](https://www.dropbox.com/developers/documentation/http/documentation)
- [pCloud API](https://docs.pcloud.com/)
- [MEGA C++ SDK](https://github.com/meganz/sdk)
- [Nextcloud WebDAV API](https://docs.nextcloud.com/server/stable/developer_manual/client_apis/WebDAV/basic.html)
- [Yandex Disk REST API](https://yandex.com/dev/disk/rest/)
- [Proton Drive developer platform](https://developer.proton.me/)
- [Box official SDKs](https://github.com/box/sdks)

