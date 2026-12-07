# 未完成待办

> 本文件只登记尚未完成的工作。已完成事项及其实现经过保留在 `changelog/`，当前产品状态见 [`README_CURRENT.md`](README_CURRENT.md)；不在这里重复存放完成日志、截图或审计报告。
>
> `P0` 为发布阻塞，`P1` 为主要产品能力，`P2/P3` 为后续或按需求触发。带「blocked」的事项须先满足所列外部条件。

## 发布阻塞

- [ ] APPIMG-PLUGINS-001r [P2]【blocked：需要一台 aarch64 真机】在原生 aarch64 设备上复跑 AppImage 运行时插件验收。双架构验收已完成（nightly `47717967975`，提交 `3a7e5eb`；插件发现/蓝奏云解析/资源搜索/凭据重启读回四项在 x86_64 本机原生与 aarch64 qemu 仿真下均通过，支持发行版基线 GLIBC≥2.38 + GLIBCXX≥3.4.32，不支持 Debian 12 / RHEL 9 / Ubuntu 22.04），详见 `changelog/2026-12.md`。残余仅一点：aarch64 一侧经 qemu-aarch64 交叉架构仿真验证，非真机，尚不能排除 NEON 代码路径、系统调用与信号处理等架构相关问题；需真机再跑一次 `scripts/accept_appimage_plugins.py`。
- [ ] RELEASE-RC-001 [P0]【blocked：等待相关 CI 通过并产出同一提交的候选包】完成 Linux、Windows、macOS 发布候选验收。覆盖下载与重启续传、浏览器扩展接管、NAS 下载卷及任务记录重启持久化；记录各平台结果。已有单机 Linux、旧 ARM 候选和 NAS 重启验证不替代同提交三平台验收。

## 桌面界面

- [ ] UI-RD-002 [P1] 完成桌面 UI 与当前原型的用户验收。`docs/design/ui-next/index.html` 是当前视觉基准；生产页面实现与运行状态仍须由用户核对，发现差异继续登记为具体任务，不以主题色或编译通过替代视觉验收。
  - [ ] C 视觉验收：在相同窗口尺寸和数据状态下核对下载、云盘、设置等主页面，确认是否接受当前界面及剩余差异。
    - [x] 添加下载任务弹层在 720 高视口不再裁掉页脚按钮（`45c277f`）：内容改走 `QScrollArea`、弹层按屏高取小，页脚固定可见；新增 `add_download_dialog_test` 三契约回归，720/高屏实测通过。用户视觉验收仍开放。
    - [x] 机器对照轮发现差异 1：下载列表（table 视图）「下载中」状态徽标底色与原型不一致。原型 `.tag.info` 蓝（实测填充 `rgb(228,233,250)`，即 `rgba(29,78,216,.12)` 叠白），生产用语义 accent 暖橙软底（实测 `rgb(250,240,236)`）。已修复：`semantic::status_color/status_soft_color` 改按原型 `.tag.*` 角色映射（downloading=info/info_soft 蓝），新增 `info_soft` token；修后实测徽标底 `rgb(237,241,252)`（蓝，alpha 差异见差异 4）。
  - [x] 机器对照轮发现差异 2：下载列表（table 视图）进度列展示内容不一致。原型仅 mini-progress 进度条、无百分比数字；生产额外渲染百分比数字。已修复：任务行与设备间传输行进度单元格均改为仅进度条，百分比数值改挂进度条 tooltip（不丢失信息），删除 `#progressPctLabel` 及 QSS 死规则；`download_page_test` 改断言进度条 value + tooltip。
  - [x] 机器对照轮发现差异 3：下载列表（table 视图）「已暂停」徽标底色/字色不一致。原型 `.tag.gray` 中性灰，生产用 warn 琥珀软底。已修复：随差异 1 的角色映射一并改为暂停/取消 = `track` 底 + `text_secondary` 字（与网格卡暂停态同色），修后实测中性灰。
  - [x] 机器对照轮发现差异 4：语义徽标软底 alpha 与原型 `.tag.*` 不一致（**家族级，已一次定夺**）。原型所有 `.tag.ok/.warn/.err/.info` 底均为全局 `rgba(...,.12)`（`styles.css` 无 `@media` 覆盖，亮暗同规则），与 `--accent-soft` 的 0.08/0.14 是两套口径；生产此前把语义软底并入同一 `soft_alpha`（0.08 亮/0.14 暗）。已改：语义软底（success/warn/danger/info_soft）固定 `const int soft_alpha = 31`（0.12×255，两模式同值），`accent_soft` 保持 36/20（0.14/0.08）；`theme_tokens.hpp` 注释说明两套口径的来源。修后 UI sandbox 1120×720 两模式实测徽标底板色 = 语义色叠 `surface` 的 0.12 混合（亮 `(228,233,250)`、暗 `(48,49,50)`），与原型 `rgb(228,234,250)` 同量级（整数 alpha 31/255 与 .12 的舍入差 ≤1/通道），旧 alpha 已不在板底出现；`theme_manager_test.SemanticTokensVaryByMode` 改钉 31/31。`accent_soft`（`{{accent_soft}}`）未动。
  - [x] 机器对照轮发现差异 5：原型 `.tag.gray`（暂停/取消徽标底）用 `--hover-bg` + `--text-2`，生产差异 3 把暂停/取消映射到 `track` 底 + `text_secondary` 字。字色一致，底色 token 不同（`hover-bg` 亮 `#f5f2ee` / 暗 `#2d2620`，`track` 亮 `#eceae6` / 暗 `#312a24`）。已定夺跟随原型：`semantic::status_soft_color` 暂停/取消改 `hover_bg`，网格卡 `cardStatusBadge[taskStatus="warn"]` 底色同步改 `{{hover_bg}}`（两视图同色，不制造新的视图间差异），`Pending/Preparing` 的 idle 态仍走 `track` 不动。原型自身形态保留：原型表格行悬停 `.tbl tbody tr:hover` 也用 `--hover-bg`，故暂停徽标在悬停行上与行底同色是原型既有取舍。测试 `StatusStyleMapsStatusToSemanticTokens` 改断言 hover_bg 并钉 `hover_bg != track` 防回退；全量 ctest 3109/3109；像素核验（`.tmp-build/check_ui_rd002_diff5.py`）确认改动完全局限在单个徽标板 bbox（817,469)-(863,485），亮 `track→hover_bg` delta `(9,8,8)`、暗 `(-4,-4,-4)`，零杂散。
  - [ ] 机器对照轮发现差异 6：原型 `.tag.ok/.warn/.err/.info` 的底色 rgb 是**硬编码亮色值**（`rgba(21,128,61,.12)` 等），无 `@media` 覆盖，故暗色原型下徽标底也是亮色叠暗底（如暗色 `.tag.info` 底≈`rgb(33,34,45)`）；生产则派生自各模式语义色（暗色 info `(147,197,253)`→底 `rgb(48,49,50)`），明显更亮。这是原型自身的不一致（`color:` 走 `var(--ok|warn|err|info)` 模式 token，`background:` 不走），需设计定夺暗色是否也跟随模式语义色；当前以生产实现为暂定。
  - [x] 机器对照轮发现差异 7：`warn_soft` 为死 token——`fluent_light.qss`/`fluent_dark.qss` 无 `{{warn_soft}}` 消费者，`semantic::status_soft_color` 也从不返回 `t.warn_soft`。已定夺**删除**而非补消费方：原型 `.tag.warn` 的 9 处实态全落在 cloud/nas-nodes/account/share-*/pair-code 屏（=本文件已 blocked 的 NAS-014/UI-ACC-*/UI-SOC-* 族），且生产侧 NAS 节点卡「离线/在线」走 `node_card` 的 `summaryValue`/`sectionLabel` 文本角色不是软底板；补消费方等于凭空造用法给死代码续命。改法=删 `theme_tokens.hpp` 成员与派生行（家族收口为 success/danger/info 三个有消费者的成员）+ 删 `theme_manager.cpp` 替换行 + 测试数组去 warn 项；`warn`（字色）保留——`statusChip[chipStatus="warn"]` 消费它，不是死 token。防复发：软底数组循环上界原为字面量 `3`，家族缩到 2 成员即越界读，改 `sizeof` 派生上界 + `static_assert(==2)`；头文件注释写明删除依据与补回方式。全量 ctest 3109/3109。**（2026-12-07 反转）差异 19 给节点卡补上真实原型锚定的 `.tag.warn` 消费方（`#nodeTag[tagRole="warn"]` 离线/未连接徽标），「无消费者」删除依据不再成立：成员与派生行、`theme_manager.cpp` 替换行、测试数组（static_assert 回到 ==3）按原注记的补回方式整体恢复。**
  - [x] 机器对照轮发现差异 8：`QPushButton#trashPurgeButton:hover` 原用 `{{danger_soft}}` 作 hover 底，原型无任何对应形态。已定夺改为 `{{hover_bg}}`（双主题 QSS）：原型 `.btn.sm.ghost.danger` 的级联里 `.btn.ghost` 的 `background: transparent`（styles.css 中排在 `.btn:hover` 之后、同特异度）压掉 hover 规则，字面原型上「彻底删除」悬停**无任何底色变化**；`hover_bg` 取的是其非 ghost 兄弟 `.btn.sm.danger`（清空回收站）悬停时的回落色，是最近的原型形态——保留可见 hover 反馈而不凭空造危险色底板。若设计坚持字面对齐（悬停零反馈），删掉该 hover 规则即可。
  - [x] 机器对照轮发现差异 9：搜索行「排序方式」原型是 `.segmented` 并列分段（相关度|大小|时间），生产是可下拉 `QComboBox`。已修复：新增 `make_segmented()`（`#viewSegmented`/`#viewSegmentButton`，与设置页同款 QSS），外观走分段、数据仍由隐藏 `QComboBox` 承载，下游 `currentData()`/`settings_.sort_by` 不变；程序化改模型时高亮反向同步。分段项数差异见差异 12。
  - [x] 机器对照轮发现差异 10：大小过滤单位原型是 `.segmented`（MB|GB）分段，生产是 `QComboBox`。已修复：同走 `make_segmented()`，模型保留 `mb`/`gb` 数据项，`options.size_unit` 取值不变。
  - [x] 机器对照轮发现差异 11：搜索区两行（搜索/排序、大小过滤）原型同包在一张 `.section-card` 静态卡内，生产是两行裸控件直接堆在页面背景上。已修复：两行包进 `#searchFilterCard`（surface 底 + card 描边 + 卡圆角），但**不复用** `#summaryCard`——后者带 `:hover` 提亮，原型该卡无悬停态；文案同步原型全角冒号「大小：」与长破折号「—」。回归：`falcon_desktop_discovery_tests` 4 用例（两行同卡、4 段排序、2 段单位、点分段/程序化改模型双向同步），全量 ctest 通过。
  - [ ] 机器对照轮发现差异 12：排序分段项数原型 3（相关度/大小/时间），生产 4（多「做种」，对应 manager 的 `seeds` 排序维度）。有意保留功能不随原型删项；需设计/用户确认是否让生产项数跟随原型。
  - [x] 机器对照轮发现差异 13：「已启用资源站」折叠区形态与原型不同。已修复：弃用 checkable `QGroupBox`（unchecked 只禁用不隐藏），改 `#engineSection` 卡内 `#engineSummary` 可点摘要行（Globe 徽标 + 标题/副标题「N 个站点 · 搜索时并发请求」+ ChevronRight/ChevronDown 图标对代替旋转）+ `#engineDetail` 真隐藏展开区（顶部 divider + 标题行 + 管理资源站钮 + `#engineGrid` 引擎卡网格 + 空态文案）；引擎卡 `#engineCard` 按 `engines.json` 启用项渲染（缩写徽标/名称/域名/已启用 tag/权重/延迟/配置钮，`setMinimumHeight(118)` 防被 Expanding 结果表压扁），列数走下载页同款 gap-aware 公式 `max(1,(w+gap)/(170+gap))`，宽度取折叠区实测宽 − 28（展开当帧父链未给 grid 分宽，`grid->width()` 报 72 假值会单列整宽堆叠），`resizeEvent` 展开态重排；长域名守卫=名称/域名标签横向 `Ignored` + tooltip。新增 chevron-{right,down}.svg（Lucide ISC）+ 双主题 QSS；`--discovery-engines` sandbox 模式两主题核验三卡并排（徽标 x≈240/530/820、卡距 290px、卡高 ~116px）；`falcon_desktop_discovery_tests` 增至 8 例（默认真隐藏/展开一启用一卡/不被挤扁/再点收起），全量 ctest 3117/3117。证据 `.tmp-build/ui-rd-002-d13/acceptance-evidence.txt`。
  - [x] 机器对照轮发现差异 14：回收站表格首列列名生产用「文件名」，原型 `<th>标题</th>`（下载页表格已先行改名，同族未跟）。已修复：`trash_page.cpp` 首列改「标题」。
  - [x] 机器对照轮发现差异 15：页头「清空回收站」原型是 `.btn.sm.danger`（卡面底+描边+危险字色，hover 落 `.btn:hover` 的 `--hover-bg`），生产用中性 `#toolButton`（透明底灰字）。已修复：换 `#trashClearButton` 专用 objectName（`#toolButton` 其余消费方不动），双主题 QSS = surface 底 + card 描边 + `{{danger}}` 字色 + hover `{{hover_bg}}`，与表内 `#trashRestoreButton` 同款 `.btn` 形态。像素核验：两主题按钮文字均为 danger 色（亮 `#b91c1c`/暗 `#f87171`，同 bbox x=[1007,1062] y=[108,118]）、描边环 rect 两主题一致 x=[945,1081] y=[100,126]。
  - [x] 机器对照轮发现差异 16：页头描述文案不一致——原型固定「删除的任务保留 7 天，到期后自动清理。」，生产写「已删除的任务与文件暂时保存在这里，可以恢复或彻底删除。」。已修复：跟随原型文案但**按保留天数设置动态生成**（天数是设置项，硬编码 7 会撒谎）：`删除的任务保留 %1 天，到期后自动清理。`；0=不清理时 `删除的任务持续保留，直至手动清空。`；`set_entries` 时随数据刷新重读设置。默认 7 天时与原型逐字一致。
  - [ ] 机器对照轮发现差异 17：行内「还原」钮 hover 生产附加 `border-color: {{accent}}`（`#trashRestoreButton:hover`），原型 `.btn:hover` 只换底不换描边（描边恒 `var(--border)`）。生产自有的悬停提示，不与原型冲突，未登记过；需设计确认保留或去掉 accent 描边。
  - [ ] 机器对照轮发现差异 18：页头计数标签（`#cardInfoLabel`「N 个条目」）是生产自有元素，原型回收站 page-head 只有标题+描述+清空钮。数据驱动的有用信息，暂定保留；需设计确认是否保留或移位。
  - [x] 机器对照轮发现差异 19：NAS 页节点卡状态（在线/未连接/连接成功/认证失败…）生产是纯文本角色（`summaryValue`/`sectionLabel`），原型是 `.tag.ok`/`.tag.warn` 软底徽标。已修复：`node_card` 状态改 `#nodeTag` + `tagRole` 属性（ok=success 软底 / warn=warn 软底，soft alpha 31 同差异 4 口径），双主题 QSS 新增 `#nodeTag[tagRole]` 三态；`warn_soft` token 按差异 7 注记补回（见该条反转说明）。`node_card` 签名 `glyph QString → icons::Id`，图标位改 `#nodeIconBox`（34×34 accent-soft 底 + Lucide 主题图标位图，原型 `.n-ico`），四处调用点迁枚举（本机 Devices/配对 User/NAS Server/好友 Users/分享组 Devices）。像素核验两主题：ok/warn 徽标文字色 + 软底合成色（亮 ok 底 `(227,240,231)`、warn 底 `(246,234,225)`；暗 ok 底 `(39,52,35)`、warn 底 `(60,48,24)`）与 token 推导一致。
  - [x] 机器对照轮发现差异 20：节点能力标签（SMB3/原生包 等）生产是纯文本，原型是 `.tag.gray`（hover-bg 底 + text-2 字）。已修复：`#nodeTag[tagRole="cap-muted"]` 灰底徽标，双主题 QSS。
  - [x] 机器对照轮发现差异 21：NAS 节点操作钮（打开目录/下发任务/测试连接/移除）生产在卡外追加行，原型 `.n-foot` 在卡内底部行（钮左端、说明文字右端）。已修复：`node_card` 增 `actions_row` 尾参，四钮包零边距 QWidget 传入，「添加于」并入同行右端；`removable_node_card`（跨设备配对卡）同款迁移。操作钮形态同步原型 `.btn.sm`：新 `#nodeFootButton`（surface 底 + divider 描边 + caption 字号，hover 落 hover_bg；disabled 守卫），移除钮 `dangerRole=true` 走 `.btn.ghost.danger`（透明底 danger 字，hover 落 danger_soft 同差异 8 兜底口径）；`#toolButton` 其余消费方不动。
  - [ ] 机器对照轮发现差异 22：节点网格列数——原型 `.node-grid` = `auto-fill minmax(240px,1fr)`（1120 宽排 3 列），生产 `card_grid(cards, 2)` 固定 2 列。实测 3 列溢出：实卡底行 4 操作钮 + 「添加于」说明最小宽 ~400px 超出 3 列轨宽（原型卡只带 1-2 钮，从不触发溢出），生产暂定 2 列；若操作钮精简（如收进「管理」菜单）可回到 3 列。需设计定夺。
  - [ ] 机器对照轮发现差异 23：原型节点卡能力区首个 chip 用裸 `.tag`（=accent-soft 底 + accent 字，styles.css 422-426 基类体，标注接入协议），其余 `.tag.gray`；生产数据 `capabilities` 无「主协议」标记且副标题已带协议，全部渲染灰底。首 chip accent 形态需设计定夺（数据模型加主协议位 vs 维持全灰）。
  - [ ] 机器对照轮发现差异 24：原型 6 个屏主按钮带 `#i-plus` 图标（download-table/download-card/cloud/friends/nas-nodes/share-groups）。已修复 ProtoPage 三屏（nas-nodes 添加节点 / friends 添加好友 / share-groups 新建分享组，`add_header_button` 增 `icons::Id` 重载，AccentText 角色随主题换色）；download/cloud 三屏是旧版页头（非 ProtoPage），仍是纯文字钮，待该屏对照轮处理。
  - [ ] 机器对照轮发现差异 25：提示条（`.notice`）原型左端是图标盒（`.ni` 圆角底 + bolt 图标），生产 `notice()` 是「●」/「i」字符徽标（共享组件，全部 proto 页一致）。字符形态是既有已验收惯例，未单页擅改；需设计定夺是否统一升级图标盒。NAS 页提示文案为生产自有（真实测试能力说明 vs 原型接入优先级愿景文案），同差异 18 逻辑暂定保留。
  - [ ] 机器对照轮发现差异 26：详情弹层「校验」格原型写 `SHA-256 · 校验中`（进行时），生产 `verification_cell_text` 只认结果态（`通过`/`失败`，无结果返回「—」）。`TaskSnapshot::verification` 是结果快照（algorithm/expected/calculated/passed），没有「校验中」中间态，要补得先在 daemon 发布 `verificationStatus=in_progress`。属协议面扩展，需设计/协议定夺，UI 侧无从单方面复刻。
  - [ ] 机器对照轮发现差异 27：剩余时长格式——原型 `剩余 00:02:02`（HH:MM:SS 零补），生产 `fmt::duration` 中文紧凑式（`2分11秒`，下载表速度列同款）。弹层已按跨页一致性取生产惯例，需设计定夺是改原型口径还是改弹层。
  - [x] 机器对照轮（1120×720，非用户验收，不替代 C 的用户判定）：下载卡片页（原型 `download-card` vs 生产 grid，同 4 任务数据态）顶栏/侧栏/页头/KPI/视图切换/卡片进度与状态徽标逐块对齐，卡片操作图标一致；设置页（`settings` vs 生产 `settings_light_1120`）三段结构、主题色球、分段控件一致，剪贴板勾选态随 `load_settings` 持久化值（本会话隔离配置里此前被写为 false，故截图未勾选；清空该配置后回落默认 true 与原型一致）；云盘页数据态不可比——原型为硬编码预置示例（COS/NAS 两卡 + 文件表，恒「已连接」），生产为空配置态（未配置云存储空态卡）或 `--cloud-saved-preview` 的两张「已保存/未连接」卡（COS `ap-guangzhou`、WEBDAV `192.168.1.20`，连接/断开操作在位），布局与原型同构，差异来自数据源而非实现。逐行像素对照另发现上述表格视图差异（徽标角色色、进度列百分比数字、暂停徽标色、软底 alpha），已单列为独立子项，非用户验收。
  - [x] 机器对照轮（原型 `006-recycle` vs 生产 `trash_light/dark_1120`，非用户验收）：页头结构（标题+描述+spacer+清空钮）、5 列表头（大小/删除时间/剩余/操作）、「剩余」格式（生产 `N 天` 向上取整/`即将清理`/`不清理`，原型静态 `4 天`）逐块一致；行内 `还原`（描边钮）/`彻底删除`（ghost 危险字色）形态一致，差异仅上述 14/15/16/17/18。空态卡生产复用 `#summaryCard` 系三页既有惯例（下载/云盘同款，原型无空态屏可比），不另立项；表格 zebra 生产属性虽开但 QSS `alternate-background-color: transparent` 抹平，视觉与原型（无 zebra）一致，非差异。新增 `falcon_desktop_trash_page_tests` 6 例，全量 ctest 3123/3123。证据 `.tmp-build/ui-rd-002-d14/acceptance-evidence.txt`。
  - [x] 机器对照轮（原型 `008-nas-nodes` vs 生产 NasNodesPage sandbox 截图，非用户验收）：页头（标题+描述+添加节点钮）、提示条、节点卡网格、原生安装卡（描述+flow 三步）逐块对齐；差异 19/20/21（状态/能力徽标、卡内操作行、.n-ico 图标板）+ 操作钮 `.btn.sm`/ghost danger 形态、原生卡文案（「Falcon 可直接装到…」前缀 + flow 步「NAS 版 Falcon 落盘到本地硬盘」/「桌面端关机仍持续下载」逐字对齐）已修复；差异 22/23/24/25 单列待设计定夺。sandbox 新增 `--nas-nodes` 模式（standalone NasNodesPage + LocalStore 夹具三节点，XDG_CONFIG_HOME 指输出目录隔离）。新增 `falcon_desktop_device_tests` 4 例（状态徽标三态/能力灰底徽标/操作钮与说明同卡/图标位图在位），全量 ctest 3127/3127。像素核验两主题 16 项全过：徽标字色/软底合成色、描边钮环、disabled 灰字、图标 accent 笔画（亮 warn `#b45309` 与 accent `#c2410c` 差 ≤18/通道，warn 检查必须区域限定，全局 tol30 会吃进 accent 钮底色）。证据 `.tmp-build/ui-rd-002-d15/acceptance-evidence.txt`。
  - [x] 机器对照轮（原型 `task-detail` vs 生产 `TaskDetailDialog` sandbox 截图，非用户验收）：副标题改任务语境（原型「name · 状态 · 2.7 MB/s · 剩余 00:02:02」→ `name · 状态 · 速度 · 剩余`，动态段仅下载中有读数时出）、六格数量改人类可读（「10.0 MB」「47.3 MB（12%）」，未知大小「—」）、底部主次调换（「完成」primary、「添加到云盘」plain）、值行字色灰→正文色（`.detail-grid b` 继承 `--text`；`info_cell` 值行新 `#infoValue` 角色，原误挂 `#sectionLabel` 组标题灰）、顺带修 `QLatin1String(" · "/"—")` 非 ASCII 字节级 mojibake（`·`/`—` 出现「Â·」乱码，全文件 10 处换 `QStringLiteral`）；`status_display_text` 三拷贝收口为 `semantic::`（头文件内联——device 测试 target 不链 status_style.cpp）+ 字节/速率/时长/剩余四式提为 `fmt::` 共享头（`DownloadPage` 静态壳委托，零调用点改动）。新增 `falcon_desktop_device_tests` 4 例（副标题动态段/完成态省略/人类可读格含未知大小/完成主色），全量 ctest 3136/3136（含他方 feature_flags 5 例）。像素核验两主题 14 项全过：accent 精确 token 填充（亮 `#c2410c`/暗 `#ffa07a`）、plain 钮零 accent 泄漏 + 内部平坦、主色按钮 glyph 字核、副标题 secondary 字核 + 值行正文字核。差异 26（校验「校验中」时态需协议面扩展）/27（剩余时长 HH:MM:SS vs 中文紧凑式）单列待设计定夺；原型「返回」按钮是 demo 页面导航非产品语义，跳过。sandbox 新增 `--task-detail` 模式（400 MB/47.3 MB/2.7 MB/s 夹具，亮暗各一张）。证据 `.tmp-build/ui-rd-002-d16/acceptance-evidence.txt`。

## 账号、分享与 NAS 联网能力

- [ ] F-FLAG-001 [P1] 设置「功能开关」关闭账号/跨设备组 → 主界面整组隐藏（用户令 2026-12-07：两开关默认开，关闭后侧栏不再显示对应入口；验收见勾选证据）。状态：代码与测试已落地待勾——设置页两开关（settings_page_sections/fields，QSignalBlocker 静默恢复）、侧栏分组容器与 set_*_visible（sidebar.cpp，组头+页面+NAS Web 管理同组收起）、主窗口接线与落盘（main_window.cpp/main_window_runtime.cpp，即时生效+QSettings desktop/cross_device_feature_enabled|account_feature_enabled+组内页兜底跳回下载页）、回归测试 falcon_desktop_feature_flags_tests 5/5 绿 + 全量 ctest 316/316 绿（0 回归）。待：commit+push+用户装机视觉验收。
> 这些界面目前有本地数据操作，但云端身份、跨设备同步和设备级授权仍依赖服务端接口；本地 CRUD 不视为联网完成。

- [ ] NAS-014 [P1]【blocked：设备组/权限远端链路与强设备身份认证完成后】从设备组打开 NAS 任务面板。获准设备可查看、暂停、继续和移除该 NAS 任务；未获同步权限的设备请求必须被拒绝。daemon 已有能力门，但当前设备 ID 由 `X-Falcon-Device` 请求头自报，客户端从配置直接填写，未与设备签名或认证通道绑定；完成可信设备身份校验前不得据此授予任务权限，也不能依赖共享 RPC token。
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
