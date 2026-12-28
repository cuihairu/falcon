# 扩展点

## 协议处理器

新协议实现 `ITransferProtocol`，通过 `DownloadEngine::register_protocol(...)` 注册。协议声明 scheme、URL 匹配和文件信息查询，为每次尝试创建对应的 `TransferSession`。执行通过会话参数中的事件出口、写屏障、预算和取消接口与引擎交互。

## 注册方式

默认工厂会注册内置处理器。手动装配引擎可调用 `register_builtin_handlers`，使用原有 handler 时还需提供可创建会话的实现。TaskManager 不会回落到旧 download 虚函数。

## 对象存储浏览器

对象存储和远端目录浏览放在 `libfalcon-storage` 中。新增厂商支持时，优先实现 `IResourceBrowser`，再通过工厂注册：

```text
IResourceBrowser
  |
  +-- S3Browser
  +-- OSSBrowser
  +-- COSBrowser
  +-- KodoBrowser
  +-- UpyunBrowser
```

资源浏览器关注：

- URL 或 bucket/key 解析。
- 列目录、查元数据、生成资源项。
- 认证和 provider 相关配置。

它不应重复实现通用下载调度。需要下载对象时，应返回可下载 URL 或交给上层使用 `DownloadEngine`。

## 网盘和资源搜索

`libfalcon-drives` 面向网盘、分享链和资源搜索。该模块适合承载：

- 分享链接识别和规范化。
- 平台元数据和账号态配置。
- 搜索引擎配置与详情解析。
- 需要平台 API 或页面解析的资源发现逻辑。

设计上要区分“识别/路由成功”和“已经拿到可下载直链”。轻量插件可以先完成识别和元数据，再由后续流程提示需要账号、客户端或平台 API。

## 不建议的扩展方式

- 不要让 `core` 直接 include 某个具体协议、对象存储或网盘实现。
- 不要把 UI、RPC、CLI 参数解析逻辑写进 handler。
- 不要把 drives 的 C ABI 误写成通用协议插件 ABI 或下载 SDK ABI。它只覆盖 `plugins/drives` 所定义的服务。
- 不要在新文档里使用旧接口名，例如 `startDownload()`、`protocol()`、`loadPlugin()`，除非代码中真的存在对应公共 API。
