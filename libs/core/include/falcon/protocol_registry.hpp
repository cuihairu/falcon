/**
 * @file protocol_registry.hpp
 * @brief Protocol handler registry
 * @author Falcon Team
 * @date 2026-04-22
 */

#pragma once

#include <string>
#include <unordered_map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <vector>
#include <utility>
#include <functional>

#include <falcon/protocol_handler.hpp>
#include <falcon/transfer_protocol.hpp>

namespace falcon {

/**
 * @brief Native session factory registration entry: metadata (name, scheme, URL match) + session factory.
 *
 * Does not inherit or wrap the legacy IProtocolHandler virtual table; registry routes by metadata.
 */
struct NativeProtocolRegistration {
    std::string protocol_name;
    std::vector<std::string> supported_schemes;
    std::function<bool(const std::string&)> can_handle;
    std::function<std::unique_ptr<TransferSession>(
        const TransferSessionParameters&)> create_session;
};

/**
 * @class ProtocolRegistry
 * @brief Registry for protocol handlers
 *
 * This class manages protocol handlers that can handle different types
 * of URLs and protocols. Handlers are registered at compile time.
 *
 * Note: This is a static registry for built-in protocol handlers,
 * not a dynamic plugin system. All handlers are linked at compile time.
 *
 * @note 线程安全：所有公共方法均可并发调用（内部以 std::shared_mutex
 *       保护 handlers_；读操作共享锁，写操作独占锁）。
 */
class ProtocolRegistry {
public:
    /**
     * @brief Constructor
     */
    ProtocolRegistry();

    /**
     * @brief Destructor
     */
    ~ProtocolRegistry();

    // Non-copyable, non-movable
    ProtocolRegistry(const ProtocolRegistry&) = delete;
    ProtocolRegistry& operator=(const ProtocolRegistry&) = delete;
    ProtocolRegistry(ProtocolRegistry&&) = delete;
    ProtocolRegistry& operator=(ProtocolRegistry&&) = delete;

    /**
     * @brief Register a protocol handler
     * @param handler Unique pointer to the handler instance
     */
    void register_handler(std::unique_ptr<IProtocolHandler> handler);

    /// Register a session-native protocol directly into the native factory table.
    void register_protocol(std::unique_ptr<ITransferProtocol> protocol);

    /// Register a native session factory directly (metadata + session factory).
    void register_session_factory(NativeProtocolRegistration registration);

    /// Whether a native session factory entry routes this URL.
    bool has_native_protocol_for_url(
        const std::string& url, const std::string& protocol_hint = {}) const;

    /// Create a session through the native factory route for this URL.
    std::unique_ptr<TransferSession> create_native_session(
        const std::string& url, const TransferSessionParameters& parameters,
        const std::string& protocol_hint = {}) const;

    /**
     * @brief Get a handler by protocol name
     * @param protocol The protocol name (e.g., "http", "ftp")
     * @return Pointer to the handler, or nullptr if not found
     */
    IProtocolHandler* get_handler(const std::string& protocol) const;

    /**
     * @brief Get a handler that can handle the given URL
     * @param url The URL to handle
     * @param protocol_hint Optional explicit protocol from a trusted sniffer
     *        ("hls"/"dash" for extensionless manifests). Empty keeps URL inference.
     * @return Pointer to the handler, or nullptr if none can handle it
     */
    IProtocolHandler* get_handler_for_url(
        const std::string& url,
        const std::string& protocol_hint = {}) const;

    /**
     * @brief Get all supported protocols
     * @return Vector of supported protocol names
     */
    std::vector<std::string> supported_protocols() const;

    /**
     * @brief List all supported schemes from all handlers
     * @return Vector of supported URL schemes
     */
    std::vector<std::string> supported_schemes() const;

    /**
     * @brief Check if URL can be handled by any registered handler
     * @param url The URL to check
     * @return true if supported
     */
    bool supports_url(const std::string& url) const;

    /**
     * @brief Get number of registered handlers
     * @return Number of handlers
     */
    size_t handler_count() const;

private:
    /// Map of protocol name to handler
    std::unordered_map<std::string, std::unique_ptr<IProtocolHandler>> handlers_;

    /// 保护 handlers_ 的读写锁（get_handler_for_url 内部递归查找，
    /// 通过 *_unlocked 辅助函数在持锁状态下完成，避免重复加锁）
    mutable std::shared_mutex mutex_;

    /// 无锁查找：要求调用方已持有 mutex_（共享或独占）
    IProtocolHandler* find_handler_unlocked(const std::string& protocol) const;

    std::shared_ptr<NativeProtocolRegistration> find_native_entry_unlocked(
        const std::string& url, const std::string& protocol_hint) const;

    /// Native protocol/factory table (protected by same mutex as handlers_; shared_ptr copied out of lock before calling factory)
    std::vector<std::shared_ptr<NativeProtocolRegistration>> native_entries_;
};

} // namespace falcon
