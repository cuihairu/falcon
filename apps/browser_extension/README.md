# Falcon Browser Extension (Chrome / Edge)

MV3 扩展：接管浏览器下载并转发给 Falcon（桌面应用或 daemon），提供媒体嗅探、
右键菜单下载、页面链接批量收集与任务面板。兼容 Chrome 及其衍生内核浏览器
（Edge、Brave、Opera 等，Chromium ≥ 114）。

## 功能

- **下载接管**：浏览器开始下载时转发给 Falcon 并取消浏览器下载。默认只接管
  安全白名单里的文件类型（zip / exe / mp4 / pdf 等真实下载类型），并带有
  1MB 的大小下限——页面小图、脚本、字体不会被打断。Options 中可编辑扩展名
  清单（输入 `*` = 全部接管；清空并保存 = 不接管任何下载）与大小下限。
- **右键菜单**：
  - 链接/视频/音频右键 → 「用 Falcon 下载」。
  - 页面右键 → 「用 Falcon 收集本页链接」打开批量选择页。
- **批量链接收集**（batch 页）：`scripting.executeScript` 提取页面全部
  http(s) 链接，支持关键字/扩展名过滤、全选/全不选，批量发送到 Falcon。
- **媒体嗅探**：检测视频/音频/HLS(.m3u8)/DASH(.mpd) 请求，popup 中选择发送；
  可选包含分片（ts/m4s），每 tab 上限 80 条。
- **任务面板**（popup）：展示 Falcon 任务列表（文件名、进度条、速度、状态）；
  daemon 模式下可直接暂停/继续。
- **双发送目标**（Options 中选择）：
  - `Falcon 桌面应用`（默认）：本地 IPC `http://127.0.0.1:51337/v1/add`，
    桌面端弹出添加对话框。
  - `Falcon daemon`：Falcon JSON-RPC（`http://127.0.0.1:6800/jsonrpc`，
    `falcon.task.create`，`token:` 认证），任务直接入队不打扰。
- 「跳过下一次下载（此 tab）」与按站点禁用（主机名后缀匹配）。
- 发送时可附带 Cookies（用于已登录资源，≤ 8KB）。
- Falcon 不可达时可回落 `falcon://add?url=...` 深链（需系统注册协议处理器）。

## 安装（开发者模式）

1. 打开 `chrome://extensions`（或 `edge://extensions`）。
2. 开启 **开发者模式**。
3. **加载已解压的扩展程序**，选择 `apps/browser_extension/` 目录。

## 桌面端 / Daemon 端

- **桌面应用**：监听 `http://127.0.0.1:51337`，`POST /v1/add` 收到 URL 后弹出
  添加对话框（202 立即应答，不阻塞）；`GET /v1/health` 可做无副作用连通性探测；
  `GET /v1/tasks`、`GET /v1/stats` 供任务面板使用。改端口需同时改扩展 Options
  与桌面端配置。
- **Daemon 模式**：即 falcon-daemon 的 Falcon RPC（HTTP/WebSocket 同端口，
  默认 6800），在 Options 中填 RPC 地址与 secret（`rpc.secret`）即可。
- Falcon 未运行时，可回落 `falcon://add?url=...`（需在 OS 层注册 `falcon://`
  协议指向 Falcon 可执行文件）。

## 嗅探说明

- 嗅探使用 `webRequest`（observational）+ `<all_urls>` host 权限，仅在
  Options 开启时工作。
- 媒体嗅探默认开启。播放后打开扩展弹窗查看当前标签页的资源；匹配到 `video` / `audio` 时也可直接用播放器右上角的 Falcon 悬浮菜单，支持多播放器选择、全屏和按站点隐藏。找不到可下载播放源时不显示悬浮菜单，仍可回到扩展弹窗的本页资源列表。扩展跳过 `blob:` 地址，仍可能发现播放器发出的独立网络请求。
- HLS / DASH 标签表示识别到清单。HLS 主清单画质选择与 DASH 点播选轨由目标端能力决定，发送前会查询 daemon；插件未编译时明确提示。扩展资源面板还支持图片、字幕和文档，可按类型/名称筛选、多选批量发送，并对失败项单独重试；图片有缩略图，字幕有文本预览。无法通过嗅探导出 DRM 保护内容。
- 「发送时包含 Cookies」默认关闭。开启前确认接收端可信，尤其注意当前选择的远程 daemon。
- 详见[浏览器资源嗅探与媒体下载](../../docs/design/browser-media-sniffer.zh.md)，包含当前能力、限制与后续验收场景。
