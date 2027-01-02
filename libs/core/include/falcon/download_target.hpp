/**
 * @file download_target.hpp
 * @brief MOB-004 target and file lifecycle abstraction for IDownloadOutput
 *
 * Extends the legacy path-only DownloadOutputFactory with path, authorized URI
 * and file-descriptor targets, capability-based random vs sequential staging,
 * and an explicit two-phase publish/abort lifecycle. Staged bytes are never
 * exposed as the final target until publish() succeeds; failed authorization,
 * insufficient space or interrupted publish can never report false completion
 * or delete the user's existing target.
 */
#pragma once

#include <falcon/download_output.hpp>

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>

namespace falcon {

enum class DownloadTargetKind : std::uint8_t {
    FilePath,
    AuthorizedUri,
    FileDescriptor,
};

enum class TargetWriteMode : std::uint8_t {
    RandomAccess,
    Sequential,
};

struct DownloadTarget {
    DownloadTargetKind kind = DownloadTargetKind::FilePath;
    std::filesystem::path path;              // FilePath target
    std::string uri;                         // AuthorizedUri (e.g. content:// / bookmark)
    std::string authorization_token;         // opaque host capability token
    int file_descriptor = -1;                // FileDescriptor (borrowed handle)
    std::uint64_t expected_size = 0;         // 0 means unknown
    bool allow_replace = false;              // refuse overwriting existing target by default
};

struct TargetCapabilities {
    bool random_write = false;
    bool seekable = false;
    bool stage_and_publish = false;
};

struct DownloadPublishResult {
    bool ok = false;
    std::string reason_code;
    std::string message;
};

class IDownloadTargetSink : public IDownloadOutput {
public:
    /// Commit staged bytes to the final target; never reports success on partial data.
    virtual DownloadPublishResult publish() = 0;
    /// Discard staged bytes only; never deletes the final target.
    virtual void abort() = 0;
    [[nodiscard]] virtual bool is_published() const noexcept = 0;
    [[nodiscard]] virtual bool is_aborted() const noexcept = 0;
};

/// Host-provided authority for authorization, staging and final publication.
class ITargetAuthority {
public:
    virtual ~ITargetAuthority() = default;  // GCOVR_EXCL_LINE
    [[nodiscard]] virtual bool authorize(const DownloadTarget& target,
                                         std::string& reason_code) const = 0;
    [[nodiscard]] virtual TargetCapabilities capabilities(
        const DownloadTarget& target) const = 0;
    [[nodiscard]] virtual std::filesystem::path staging_path(
        const DownloadTarget& target,
        const std::filesystem::path& staging_root) const = 0;
    virtual DownloadPublishResult publish(const std::filesystem::path& staged_path,
                                          const DownloadTarget& target) = 0;
};

/// Default authority for on-disk path targets (atomic rename on publish).
class DefaultTargetAuthority final : public ITargetAuthority {
public:
    [[nodiscard]] bool authorize(const DownloadTarget& target,
                                 std::string& reason_code) const override;
    [[nodiscard]] TargetCapabilities capabilities(
        const DownloadTarget& target) const override;
    [[nodiscard]] std::filesystem::path staging_path(
        const DownloadTarget& target,
        const std::filesystem::path& staging_root) const override;
    DownloadPublishResult publish(const std::filesystem::path& staged_path,
                                  const DownloadTarget& target) override;
};

struct TargetSinkCreation {
    std::unique_ptr<IDownloadTargetSink> sink;
    TargetWriteMode mode = TargetWriteMode::Sequential;
    std::string reason_code;
};

[[nodiscard]] TargetSinkCreation make_download_target_sink(
    const DownloadTarget& target,
    std::shared_ptr<ITargetAuthority> authority,
    const std::filesystem::path& staging_root);

const char* download_target_kind_name(DownloadTargetKind kind) noexcept;

} // namespace falcon
