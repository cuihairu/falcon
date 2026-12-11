# 扩展点

Falcon 当前的扩展方式以 C++ 接口和 CMake feature 为主。这里的“插件”指进程内协议处理器或资源浏览器，不代表已经稳定承诺外部动态插件 ABI。

## 协议处理器

新增下载协议时，实现 `IProtocolHandler`：

```cpp
class MyProtocolHandler final : public falcon::IProtocolHandler {
public:
    std::string protocol_name() const override;
    std::vector<std::string> supported_schemes() const override;
    bool can_handle(const std::string& url) const override;
    falcon::FileInfo get_file_info(const std::string& url,
                                   const falcon::DownloadOptions& options) override;
    void download(falcon::DownloadTask::Ptr task,
                  falcon::IEventListener* listener) override;
    void pause(falcon::DownloadTask::Ptr task) override;
    void resume(falcon::DownloadTask::Ptr task,
                falcon::IEventListener* listener) override;
    void cancel(falcon::DownloadTask::Ptr task) override;
};
```

最低要求：

- `protocol_name()` 必须稳定且唯一。
- `supported_schemes()` 应列出可直接通过 scheme 匹配的 URL。
- `can_handle()` 应覆盖特殊 URL、文件后缀、私有编码链接等非标准识别逻辑。
- `download()` 接收已有 `DownloadTask::Ptr`，不要自行创建新的 task。
- 状态、进度、错误和完成结果应通过 task 和 listener 回传。

## 注册方式

当前有两种注册路径：

- 通过 `DownloadEngine::register_handler()` 手动注册自定义 handler。
- 通过 `libfalcon-protocols` 的 `register_builtin_protocol_handlers()` 在应用入口显式注册内置 handler（`DownloadEngine::register_builtin_handlers(...)`）。

内置 handler 受 CMake 开关控制，例如：

```bash
cmake -B build -S . \
  -DFALCON_ENABLE_HTTP=ON \
  -DFALCON_ENABLE_FTP=ON \
  -DFALCON_ENABLE_BITTORRENT=ON
```

如果 handler 依赖 libcurl、OpenSSL、libssh 等外部库，CMake 配置阶段会检查依赖是否存在。依赖缺失时，对应 feature 可能被关闭。

## 协议委托

部分私有协议不会直接下载文件，而是解析出真实 HTTP/FTP URL 后委托给其他 handler。为此，核心库提供了可选扩展接口 `protocol_handler_extension.hpp`：

```cpp
class IProtocolHandlerWithRegistry {
public:
    virtual void set_protocol_registry(ProtocolRegistry* registry) = 0;
};
```

`DownloadEngine` 加载 handler 后会尝试设置 `ProtocolRegistry`，支持该扩展的 handler 可以在内部二次路由。

适用场景：

- Thunder、QQDL、FlashGet 这类私有编码协议。
- ED2K 或 HLS 中需要复用 HTTP/FTP 下载能力的场景。
- 不希望私有协议实现直接依赖某个具体 handler 类时。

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
- 不要把外部动态插件 ABI 当作稳定能力暴露给用户，当前代码还没有形成这层兼容承诺。
- 不要在新文档里使用旧接口名，例如 `startDownload()`、`protocol()`、`loadPlugin()`，除非代码中真的存在对应公共 API。
