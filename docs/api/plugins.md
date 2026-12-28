# Protocol API

Implement `ITransferProtocol` for new protocols. Create a fresh session with the supplied task identity and generation for each attempt. Declaration from `falcon/transfer_protocol.hpp`.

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

Register with `engine.register_protocol(...)`. The older `IProtocolHandler` interface is still present. Execution requires a session provider. TaskManager does not fall back to the handler download method. See the [developer guide](../developer/plugins).

## ProtocolRegistry

The registration and lookup interface currently exposed by the public headers is `ProtocolRegistry`, which registers and resolves protocol handlers.

### Main interface

```cpp
class ProtocolRegistry {
public:
    ProtocolRegistry();
    ~ProtocolRegistry();

    void register_handler(std::unique_ptr<IProtocolHandler> handler);
    IProtocolHandler* get_handler(const std::string& protocol) const;
    IProtocolHandler* get_handler_for_url(const std::string& url) const;

    // Built-in handler 装载不在注册表内：
    // 见 falcon::register_builtin_protocol_handlers()（falcon/protocols/builtin_handlers.hpp）
    std::vector<std::string> supported_protocols() const;
    std::vector<std::string> supported_schemes() const;
    bool supports_url(const std::string& url) const;
    size_t handler_count() const;
};
```

### Usage example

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
