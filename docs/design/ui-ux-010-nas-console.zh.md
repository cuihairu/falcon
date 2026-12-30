# UI-UX-010 OpenWrt LuCI 与飞牛 fnOS 设备控制台对齐契约

2026-12-30 · [OpenWrt 原型](ui-next/openwrt.html) · [fnOS 原型](ui-next/fnos.html) · [逐屏核对](ui-next/qt-parity.zh.md)

## 真实链路与演示边界

原型是离线演示（不发起真实 RPC）。本项只把**已有真实链路**对齐到原型结构，不伪造设备侧配置、任务或容器：

| 界面/能力 | 真实来源 | 状态 |
|---|---|---|
| 下载任务（活动/等待） | daemon `falcon.task.active` / `falcon.task.waiting` | 真实 RPC |
| 历史记录 | daemon `falcon.task.stopped` | 真实 RPC |
| 文件浏览 | `falcon.listDir` / `falcon.listStorages` / `falcon.listStorageDir` | 真实 RPC |
| 设备配对 | `falcon.pairStatus` / `pairStart` / `pairCancel` / `pairRemoveDevice` | 真实 RPC |
| 断线重连 / 空队列 | RPC 错误与空结果 | 真实判定 |
| OpenWrt LuCI 11 项 UCI 设置 | `/etc/config/falcon` 的 LuCI CBI 模型 | 真实 UCI，仅在设备 LuCI 页面读写 |
| 运行日志筛选 | LuCI `logread -e falcon` 最近 25 条 | 真实日志源 |
| Docker Compose 首次部署 | `fnos.html` 静态说明 | 原型演示，不创建容器 |

Qt-free 事实源 `apps/desktop/src/services/nas_console_policy.{hpp,cpp}`：
- `uci_fields()` 钉住 11 个真实 UCI 字段与「服务与存储 4 / 传输限制 2 / 连接与访问 5」三组；`uci_warnings()` 仅依据真实 UCI 值提示内存盘路径、外网监听无密钥、非法端口与负限速。
- `fnos_screens()` 与 `all_real_rpc_screens_backed()` 明确 5 项有真实 RPC、1 项为演示；`scenario_from()` 只按真实服务状态、RPC 成败与活动任务数分类（Stopped/RpcError/EmptyQueue/Running），不凭预设样本切场景。
- `classify()` 按节点真实协议/端点区分 OpenWrt LuCI 与 Falcon 节点；`validate_console_endpoint()` 剔除凭据、query 与 fragment，仅放行 http(s) 有效主机。

## OpenWrt LuCI 对齐

- `packaging/openwrt/usr/lib/lua/luci/model/cbi/falcon.lua`：保留全部 11 个字段名与语义，按三组呈现；保存并应用仍由 `/etc/init.d/falcon` 重启生效。
- `packaging/openwrt/usr/lib/lua/luci/controller/falcon.lua`：`api_status` 增加真实 UCI `download_dir` 输出；`api_add` / `api_control` 维持 `test_post_security()` 与既有方法白名单，不新增 UCI 写入接口。
- `packaging/openwrt/usr/lib/lua/luci/view/falcon/status.htm`：传输面板 / 服务设置 / 运行日志三入口、四张真实统计卡、全部/下载中/等待中/已暂停筛选与文件名搜索、日志关键词筛选、空队列与 RPC 失败提示及「重新连接」、「新任务保存到」与「更改目录」入口；所有远程文本走 DOM `textContent`。

## daemon Web 控制台（fnOS 四屏）对齐

- `apps/daemon/src/rpc/web_console_assets.cpp`：下载任务 / 历史记录 / 文件浏览 / 设备配对四屏，`历史记录` 独立渲染 `falcon.task.stopped`；空队列与 RPC 断线重连显式提示；`console-boundary` 明示 Docker Compose 首次部署与 OpenWrt UCI/LuCI 日志为演示/设备侧能力，不写入设备配置，也不发明 `falcon.uci.set` / 部署 RPC。
- `apps/desktop/src/pages/device_pages.cpp`：`NasWebPage` 按 `classify()` 生成 OpenWrt LuCI 面板或 Falcon 节点 `/web` 控制台入口，并展示真实链路与演示边界卡；不伪造任务统计或进度条。

### 浏览器布局与交互

- [正式控制台空队列截图](ui-next/previews/daemon-web-empty.png) 来自 Windows 本机构建的 `falcon-daemon.exe`。桌面使用左侧导航，窄窗口使用顶部导航，明暗主题跟随系统。
- 下载任务和历史记录分别按状态、文件名或任务编号筛选。筛选仅作用于已加载的数据。当前请求加载全部活动任务、前 50 条等待任务和前 50 条历史记录。无记录、没有匹配结果和连接中断分别提供不同的提示与恢复路径。
- 在任务页展开新建下载，切换到其他页面时自动收起。移除任务、历史记录或配对设备前请求确认。目录列表只接受最近一次导航请求的结果。
- 口令提交后清空输入框。暂时断线时隐藏控制台，可以重新连接。主动断开时清除本页口令、表格和配对信息，取消未完成的请求。

## 验证

- Qt-free 策略 `NasConsolePolicyTest` 4 项；Qt `NasWebPageTest.ConsoleKindAndBoundaryMatchesRealRpc` 1 项；daemon `JsonRpcServerPairingTest.WebConsoleScreensMatchFnosRealRpcBoundary` 1 项；契约脚本 `scripts/verify_nas_console_parity.py` 2 项（自测 allow 1/1、forbid 9/9；仓库检查 11 字段 / 3 组 / 10 真实 RPC 方法 / 诚实边界）。
- `ctest -L UI-UX-010` 8/8；设备与控制台联合 33/33；内联 JS `node --check` 两份均通过。
- 2026-12-31 在 Windows 上用 Chrome 连接本机 daemon，使用临时任务库和回环 HTTP 服务完成 4 KiB 文件下载。检查了错误口令、空状态、历史筛选、浏览目录、断线重连及请求返回前退出。320、390、760、980、1200 像素宽度下逐页检查，四个页面均无横向溢出。
- 本机验证没有覆盖真实飞牛 NAS、OpenWrt 路由器或跨设备配对。实机验收继续跟踪 UI-RD-002。
