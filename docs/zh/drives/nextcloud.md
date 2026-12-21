# Nextcloud 插件

- 当前状态：`libs/storage` 已有原生 WebDAV 存储预设，完整运行时网盘插件尚未完成
- 必须实现：应用密码或 OAuth、PROPFIND 元数据、GET/PUT 流式传输、可恢复传输策略、MOVE/COPY/DELETE、公共分享管理和隔离测试
- 兼容方案：使用 WebDAV 和 OCS API，不引入厂商专用 C++ SDK
