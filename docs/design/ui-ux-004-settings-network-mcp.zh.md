# UI-UX-004 偏好设置、网络与 MCP 契约

2026-12-30 · [原型验收项](../design/ui-next/qt-ux-plan.zh.md#ui-ux-004) · [逐屏核对](../design/ui-next/qt-parity.zh.md)

## 范围

对应原型 F-10、F-11：把「关于与更新」拆分为「软件更新」与「关于 Falcon」两个独立入口，设置页统一为六组、16 个入口并支持搜索与直接跳转；手动代理与后台服务按需展开字段且切换模式不清除草稿；MCP 前置条件未满足时提供直达网络设置与返回入口，客户端模板明确标注占位符、复制不含行号与真实密钥。

## 六组 16 入口索引

Qt-free 事实源：`apps/desktop/src/services/settings_navigation_policy.{hpp,cpp}`；`validate_index()` 保证 6 组、16 入口、标题与锚点唯一且归属合法。

| 组 | 入口 |
|---|---|
| 个性化 | 外观、常规、悬浮速度窗 |
| 下载与传输 | 下载、上传与做种、网络连接 |
| 文件管理 | 存储、播放 |
| 资源发现 | 资源站、浏览器与剪贴板 |
| 系统集成 | 通知、AI 与 MCP、功能开关 |
| 应用 | 高级、软件更新、关于 Falcon |

- 左侧导航按 `groups()` 插入组标题，16 个入口按钮沿用 `settingsCategory` 对象名以兼容既有导航测试。
- `filter()` 按组名、入口名与「分组 / 入口」标签匹配；页面内再按卡片布局树中的行标题、说明与按钮文本兜底搜索（设置行控件以 `SettingsPage` 为 QWidget 父对象，因此按布局树而非 `QGroupBox::findChildren` 收集）。
- `resolve()` 精确解析入口名或「分组 / 入口」用于直接跳转；`SettingsPage::navigate_to_setting()` 命中后勾选对应分类按钮，未命中时退化为关键词过滤。
- 搜索「更新渠道」只命中「软件更新」卡片；切换入口保留代理与更新草稿。

## 软件更新与关于 Falcon

- 「软件更新」（`softwareUpdateSection`）：当前桌面版本（`UpdateChecker::current_version()`，来自 `falcon::VERSION_STRING`）、检查结果、手动「检查更新」按钮、更新渠道（稳定版 / 开发版）、自动检查开关与检测周期（每天 / 3 天 / 7 天）。
  - 关闭自动检查后检测周期控件禁用，仍可手动检查；开关重新打开恢复周期可改。
  - 切换渠道清空上次检查结果，避免把稳定版结果错误归属到开发版。
  - 与原型一致，只提供 GitHub 发布页链接，不做自动下载或安装。
- 「关于 Falcon」（`aboutSection`）：应用版本（`QCoreApplication::applicationVersion()`，缺失时以核心版本回显）、编译版本（`falcon::VERSION_STRING`）、编译日期（构建时注入 `FALCON_BUILD_DATE`，缺失显示「未知」）、构建提交（`FALCON_BUILD_COMMIT`，缺失显示「未知」）、平台（`QSysInfo::prettyProductName()` / `QGuiApplication::platformName()`）、核心版本、Qt 编译版本（`QT_VERSION_STR`）、Qt 运行库版本（`qVersion()`）、开源协议（Apache License 2.0）与时区。
  - 不使用任何写死的示例日期、提交号、版本或运行时间；不使用文件修改时间或当前工作区 HEAD 代替构建信息。
  - 「复制版本信息」经 `about_version_policy::format_version_info()` 生成，并由 `is_safe_version_text()` 守卫：拒绝目录（`:\\`、`/users/`、`/home/`、`appdata`）、设备标识（`device_id`、`machineid`）与凭据字段（`secret`、`password`、`token`），通过后写入剪贴板，否则拒绝复制并给出反馈。
  - 协议与第三方声明指向仓库根目录 `LICENSE` 与 `THIRD-PARTY-NOTICES.md`；示例依赖清单仍以原型说明为准，正式版应按实际随包组件提供。

## 网络连接与 MCP

- 手动代理：选择「手动配置」后展示协议、主机端口与认证字段；切换「不使用 / 系统代理 / 手动配置」只改变可见与可用态，不清除已填草稿。
- 后台服务：启用 Daemon 模式后展示 RPC URL 与密钥，MCP 地址由 RPC URL 推导（去 `/jsonrpc` 接 `/mcp`），访问令牌与 RPC 密钥同源。
- MCP 前置条件：Daemon 未启用时状态行如实说明，并显示「前往网络连接」直达按钮；网络连接卡提供「返回 AI 与 MCP」按钮（Daemon 关闭时可见），形成往返入口。
- 模板与复制：`mcp_template_policy` 识别 `<你的 RPC 密钥>` 占位符并展示「模板 · 含占位符，请替换真实密钥」；`McpConfigPreview` 的行号绘制在独立 gutter 中，`copy_is_clean()` 再拦截行号前缀与真实密钥泄露；高亮与「放大查看」保留，复制内容与预览文本一致且不含输入密钥。
- 诚实边界：`mcp.enabled` 仍是 daemon 启动期配置（写 `daemon.json`，重启 daemon 后生效）；daemon 无运行状态/会话审计接口，生产页不伪造「运行中」「会话数」或「调用记录」。代理当前仅作用于 Qt 应用层网络请求，引擎侧接线见 `qt-parity.zh.md` 遗留项。

## 验证与诚实边界

- Qt-free 策略：`SettingsNavigationPolicyTest` 4 项、`AboutVersionPolicyTest` 3 项、`McpTemplatePolicyTest` 2 项。
- Qt 集成：`SettingsNavigationPageTest` 6 项（六组 16 入口与双卡、搜索与直达、自动检查/渠道/周期、关于页版本与隐私复制、MCP 往返与模板复制、跨入口草稿保留）。`ctest -L UI-UX-004` 24/24。
- 桌面联合回归：设置导航、AI 与 MCP、资源站、完成文件、下载队列/页面、发现页、功能开关共 108/108 通过。
- 原型为浏览器交互演示，Qt 实机缩放、高对比度与跨屏视觉验收仍归 `UI-RD-002`；OpenWrt/fnOS 控制台、Windows 托盘角标、Linux 桌面菜单和上传空状态分别登记为 `UI-UX-007`～`UI-UX-010`。
