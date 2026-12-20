# DIAG-002 符号归档验收

- 模块：`falcon-cli`
- 平台/架构/提交：`windows` / `x64-windows` / `2a5aaf5c876760a915250418d217106baa60de4a`
- 调试标识：`75D9F024-71CB-4528-B8BE-2D5F95F97493-1`
- 测试转储：C:/Users/cui/Workspaces/falcon/docs/performance/diag002-symbol-test-dump.json
- 还原函数：`falcon::cli::parse_size_bytes`
- 还原源码行：`C:\Users\cui\Workspaces\falcon\apps\cli\src\arg_parser.cpp:37`
- 错误提交：拒绝
- 错误调试标识：拒绝

结论：CI 私有归档的 manifest 与真实 PDB 调试标识一致，测试转储可还原函数与源码行；错误版本的符号不匹配。
