# R5 2026-12-10：对话框字段 → 引擎映射回归

## 背景
todo.md 可开工项已清空（其余均待设计定夺 / 用户视觉验收 / 阻塞），不做伪造勾选；本轮选基础设施面补测 + 补文档。

## 改动（e7feaad）
- `apps/desktop/tests/add_download_task_from_dialog_test.cpp` + CMake target `falcon_desktop_add_task_tests`
- `libs/storage/tests/unit/mock_http_server.hpp`：`last_request_headers()` / `last_request_header()`
- `docs/developer/testing.md`：Desktop (Qt) tests 节

## 验证
- `falcon_desktop_add_task_tests` 1/1 PASSED；负对照（摘掉 `options.user_agent` 映射）FAILED 于 UA 头断言
- `falcon_desktop_storage_tests` 24/24、`falcon_desktop_cloud_page_tests` 6/6、`falcon_storage_tests` 472/472（均 mock_http_server.hpp 依赖方）
- 全量构建链接通过

## 踩坑
- 引擎默认无协议处理器：`add_task` 抛 Unsupported protocol；须 `register_handler_factory(create_http_handler)` 并链接 `Falcon::protocols`
- MockHttpServer 非 RawHandler 只回 GET：HTTP 插件先 HEAD 探测尺寸 → 405，须同时放行 HEAD
- 先前的 `git status -sb` 显示 `main...origin/main` 不等于已推送——比较 `origin/main` 提交号确认
