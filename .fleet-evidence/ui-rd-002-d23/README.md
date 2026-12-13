# UI-RD-002 差异 23：侧栏分组重叠

日期：2026-12-14  
基准：`docs/design/ui-next/index.html`  
生产截图：VS2026 Release `falcon-ui-sandbox`，1120×720，隔离配置目录，系统中文字体，亮/暗主题。

## 结果

「跨设备与节点」和「账号与分享」组头不再与各自的首个导航项重叠。分组容器在创建时直接接收组头及导航布局；组内导航控件由对应分组拥有，不再把已挂入主布局的嵌套布局再迁移到功能组。

| 主题 | 截图 |
|---|---|
| 亮色 | ![亮色主题侧栏](sidebar-light-1120.png) |
| 暗色 | ![暗色主题侧栏](sidebar-dark-1120.png) |

## 验证

- `cmake --build build-msvc --config Release --target falcon_desktop_feature_flags_tests`：通过。
- `falcon_desktop_feature_flags_tests.exe --gtest_filter=SidebarFeatureFlags.*`：4/4 通过；覆盖默认组头/导航项父链和矩形不相交、分别隐藏两个组及同时隐藏。
- `cmake --build build-msvc --config Release --target falcon-ui-sandbox`：通过。
- `falcon-ui-sandbox <output-dir>`：生成 52 张矩阵截图；人工核对本文件所列亮/暗 1120×720 主页面。
- Qt review lint（当前 diff）：0 finding；内联复核 A1–A6 未发现新问题。
