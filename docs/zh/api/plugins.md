# 协议 API

新增协议实现 `ITransferProtocol`。每次执行生成独立会话，执行代次从传入参数保留。声明摘自 `falcon/transfer_protocol.hpp`。

```cpp
class ITransferProtocol {
public:
    virtual ~ITransferProtocol() = default;

    [[nodiscard]] virtual std::string protocol_name() const = 0;
    [[nodiscard]] virtual std::vector<std::string> supported_schemes() const = 0;
    [[nodiscard]] virtual bool can_handle(const std::string& url) const = 0;
    [[nodiscard]] virtual FileInfo get_file_info(
        const std::string& url, const DownloadOptions& options) = 0;
    [[nodiscard]] virtual std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) = 0;
};
```

通过 `engine.register_protocol(...)` 注册。原有 `IProtocolHandler` 接口仍存在，执行时还需会话提供方。TaskManager 不会退回 handler 的 download 方法。见[开发指南](../developer/plugins)。

## ProtocolRegistry

当前公共头文件里对外可见的注册与查询接口是 `ProtocolRegistry`，负责注册和查询协议处理器。

### 主要接口

```cpp
class ProtocolRegistry {
public:
    ProtocolRegistry();
    ~ProtocolRegistry();

    void register_handler(std::unique_ptr<IProtocolHandler> handler);
    IProtocolHandler* get_handler(const std::string& protocol) const;
    IProtocolHandler* get_handler_for_url(const std::string& url) const;

    // 内置 handler 装载不在注册表内：
    // 见 falcon::register_builtin_protocol_handlers()（falcon/protocols/builtin_handlers.hpp）
    std::vector<std::string> supported_protocols() const;
    std::vector<std::string> supported_schemes() const;
    bool supports_url(const std::string& url) const;
    size_t handler_count() const;
};
```

### 使用示例

```cpp
falcon::ProtocolRegistry registry;
falcon::register_builtin_protocol_handlers(registry);  // libs/protocols 提供

for (const auto& protocol : registry.supported_protocols()) {
    std::cout << protocol << std::endl;
}

if (auto* handler = registry.get_handler_for_url("https://example.com/file.zip")) {
    std::cout << handler->protocol_name() << std::endl;
}
```
