# UI-UX-002 资源站与资源搜索契约

2026-12-30 · 对应 `docs/design/ui-next/qt-ux-plan.zh.md#ui-ux-002`（F-04、F-05、F-09）

## 实现锚点

| 关注点 | 实现 |
|---|---|
| Qt-free 策略 | `apps/desktop/src/services/resource_site_policy.{hpp,cpp}`：`make_summary`、`toggle_feedback`、`candidate_label`/`candidate_confirmation`/`candidate_to_engine`、`enabled_label` |
| 设置页 | `apps/desktop/src/pages/settings_page_search_engines.{cpp}`、`settings_page.hpp` |
| 发现页 | `apps/desktop/src/pages/discovery_page.{hpp,cpp}`：`showEvent` 返回同步、`refresh_engines_section` |
| 回归测试 | `apps/desktop/tests/resource_site_policy_test.cpp`（3 项）+ `apps/desktop/tests/resource_site_settings_test.cpp`（5 项） |

## 四态摘要与引导

设置页与发现页共用 `make_summary(loaded, engines)`，四态口径一致：

| 场景 | 摘要文案 | 引导动作 |
|---|---|---|
| 没有配置站点 / 读取失败 | 「尚未添加资源站」/「无法读取资源站配置」 | 「添加资源站」/「重试读取」 |
| 全部关闭 | 已配置并显示总数、启用数为 0 | 「管理并启用」，指向设置页「资源站」页签 |
| 部分启用 | 显示已启用 / 总数及已启用站点名 | 「管理资源站」 |

读取失败时 `engines.json` 原文件保持字节不变，禁用添加/候选添加，显示错误说明与「重试」按钮；已有自定义规则与启用状态绝不被默认模板覆盖。

## 站点行、高级区域与保存反馈

- 每行显示：启停开关、`已启用`/`已关闭` 文字、名称、域名；域名与完整 URL 放 tooltip。
- 权重、解析规则、参数、全局并发/超时/代理与配置文件入口收纳在「高级配置与候选站点」折叠区；启停、新增、编辑、删除与全局参数均自动写盘并在下一次搜索生效，不提供无意义的「应用」按钮。
- `toggle_feedback()` 统一反馈：成功显示「已启用/已关闭 + 自动保存 + 下次搜索生效」；写入失败（如临时文件被占用）回滚开关与计数，提示「已恢复原开关与计数，配置文件未改动」并提供「重试」。
- 自定义 `params`/`selectors`/`headers` 与未知字段由 `SearchEngineCatalog::set_enabled()` 原样保留。

## 候选站点与同意边界

- `SettingsPage::set_candidate_sites()` 可注入候选模板；生产默认空列表，**Falcon 不内置任何第三方站点适配器或默认联网目标**。
- 每个候选必须带 `purpose` 与 `destination`，在高级区展示「名称 · 请求目的地（用途）」，点击「选择并添加」后弹出确认，列出用途、目的地与「不会自动联网」说明。
- `candidate_to_engine()` 恒将 `enabled=false`：用户确认添加后仍需手动启用并发起搜索，才会向该目的地发送关键词。

## 发现页同步与独立菜单

- `DiscoveryPage::showEvent()` 返回本页时重读 `engines.json`，同步摘要副标题、展开卡片网格与「搜索资源站」按钮可用态；无启用站点或读取失败时禁用搜索入口并说明原因，关键词与排序/大小筛选条件保持不变。
- 资源搜索（`discovery`）与资源嗅探（`sniff`）继续使用独立菜单与页面，不合并入口。

## 验证与诚实边界

- 验证：`ctest -L UI-UX-002`（5/5 Qt 集成）+ `ResourceSitePolicyTest.*`（3/3 Qt-free 策略）+ `DiscoveryPageTest.*`（18/18），联合 `SearchEngineCatalogTest`/`SettingsPage`/`FeatureFlags` 共 80/80 通过。
- 写失败与读失败通过可复现的临时目录夹具注入（阻断 `engines.json.tmp`、写入损坏 JSON）；真机高 DPI、主题与跨屏视觉走查仍归 `UI-RD-002`，本任务不虚报这些环境通过。
- 原型中的 5 个预置站点仅用于 `ui-next` 浏览器演示，不写入 Qt 生产配置；生产候选模板由宿主显式注入。
