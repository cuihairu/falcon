#pragma once

#include <falcon/download_options.hpp>
#include <falcon/download_task.hpp>
#include <falcon/event_listener.hpp>
#include <falcon/types.hpp>
#include <falcon/transfer_session.hpp>

#include <memory>
#include <string>
#include <vector>

namespace falcon {

/// Protocol handler interface for implementing download protocols
class IProtocolHandler {
public:
    virtual ~IProtocolHandler() = default;  // GCOVR_EXCL_LINE

    /// Get protocol name (e.g., "http", "ftp", "magnet")
    [[nodiscard]] virtual std::string protocol_name() const = 0;

    /// Get supported URL schemes (e.g., {"http", "https"})
    [[nodiscard]] virtual std::vector<std::string> supported_schemes() const = 0;

    /// Check if this handler can handle the given URL
    /// @param url The URL to check
    /// @return true if this handler supports the URL
    [[nodiscard]] virtual bool can_handle(const std::string& url) const = 0;

    /// Get file information without downloading
    /// @param url The URL to query
    /// @param options Download options
    /// @return File information
    /// @throws NetworkException on network error
    [[nodiscard]] virtual FileInfo get_file_info(const std::string& url,
                                                  const DownloadOptions& options) = 0;

    /// Legacy task/listener download entry. Not called by production TaskManager
    /// (native TransferSession execution only); kept for external legacy handlers.
    /// @param task The download task
    /// @param listener Event listener for callbacks
    /// @throws NetworkException on network error
    /// @throws FileIOException on file error
    virtual void download(DownloadTask::Ptr task, IEventListener* listener) = 0;

    /// Pause an active download
    /// @param task The download task to pause
    virtual void pause(DownloadTask::Ptr task) = 0;

    /// Resume a paused download
    /// @param task The download task to resume
    /// @param listener Event listener for callbacks
    virtual void resume(DownloadTask::Ptr task, IEventListener* listener) = 0;

    /// Cancel a download
    /// @param task The download task to cancel
    virtual void cancel(DownloadTask::Ptr task) = 0;

    /// Request that a protocol-native seeding phase stop when safe. Other
    /// protocols may ignore this command.
    virtual void request_stop_seeding(TaskId task_id) { (void)task_id; }

    /// Set protocol-wide upload cap in bytes/second (0 = unlimited).
    /// Protocols without upload support may keep the default no-op behavior.
    virtual void set_global_upload_speed_limit(BytesPerSecond limit) {
        (void)limit;
    }

    /// Check if protocol supports resume
    [[nodiscard]] virtual bool supports_resume() const { return false; }

    /// Check if protocol supports segmented download

    /// Get handler priority (higher = preferred when multiple handlers match)
    [[nodiscard]] virtual int priority() const { return 0; }
};

/// Factory seam for protocols migrated to immutable execution sessions.
/// Kept separate from IProtocolHandler so each built-in protocol can move as
/// an atomic task; the old entry point is removed after all protocols migrate.
class ITransferSessionProvider {
public:
    virtual ~ITransferSessionProvider() = default;  // GCOVR_EXCL_LINE
    /// Return a native session for the requested mode. Null or exception fails
    /// the task explicitly; TaskManager never falls back to legacy download().
    [[nodiscard]] virtual std::unique_ptr<TransferSession> create_session(
        const TransferSessionParameters& parameters) = 0;
};

/// Factory function type for creating protocol handlers
using ProtocolHandlerFactory = std::unique_ptr<IProtocolHandler> (*)();

}  // namespace falcon
