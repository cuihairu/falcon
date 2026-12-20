# SNIFF-010 HTTPS 调试代理隔离评估（2026-12-20）

- 结论：不内置代理，不修改系统全局信任库。仅在隔离测试环境复用用户已授权的调试代理；默认关闭。
- 自动检查：13/13 通过。
- 失败项：无。
- 运行方式：`python scripts/evaluate_https_debug_proxy.py --csv <path> --report <path>`。

| 场景 | 结果 | 证据 |
|---|---|---|
| default-off | pass | HTTPS debug proxy is opt-in; no system trust store change by default |
| authorized-target | pass | explicit host and subdomain are allowed |
| unauthorized-target | pass | unlisted host is rejected before any session starts |
| client-trust-refusal | pass | client that does not trust the isolated CA reveals no request |
| upstream-invalid-cert | pass | upstream certificate verification is never disabled |
| protocol-http1 | pass | HTTP/1.1 is supported by an isolated proxy |
| protocol-h2 | pass | HTTP/2 support depends on negotiated ALPN and proxy mode |
| protocol-h3 | pass | HTTP/3/QUIC is not decrypted; show connection statistics only |
| deadline-stop | pass | session stops at the configured 300s deadline |
| header-redaction | pass | credential headers are masked; non-sensitive trace id is kept |
| url-redaction | pass | signature and token query parameters are removed |
| crash-config-recovery | pass | abnormal exit leaves a state file; next start restores original config |
| crash-config-recovery-no-original | pass | session-created config is removed when the user had no prior config |

## 集成边界

1. 只有明确授权的本机测试应用与目标域名可以进入会话；未授权目标在启动前拒绝。
2. 客户端不信任隔离 CA 或应用使用独立信任库/证书固定时，显示「未观察到请求」，不得禁用证书校验。
3. 上游证书无效时终止该请求；HTTP/3/QUIC 只显示连接统计，不承诺解密。
4. 仅保存脱敏摘要：授权头、Cookie、Set-Cookie 和签名查询参数一律不落盘。
5. 手动停止、超时或异常退出都走同一恢复路径；恢复失败时保留未恢复项目并提示用户处理。

本评估不启动真实代理，也不安装根证书；上述运行时边界由隔离环境中的集成测试在启用功能前复核。
