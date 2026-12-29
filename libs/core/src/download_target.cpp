/**
 * @file download_target.cpp
 * @brief MOB-004 staged target sink and atomic publication lifecycle
 */

#include <falcon/download_target.hpp>

#include <falcon/positioned_output.hpp>

#include <algorithm>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace falcon {

namespace {

std::uint64_t fnv1a(const std::string& text) {
    std::uint64_t hash = 14695981039346656037ULL;
    for (unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ULL;
    }
    return hash;
}

std::string target_identity(const DownloadTarget& target) {
    switch (target.kind) {
        case DownloadTargetKind::FilePath:
            return "path:" + target.path.generic_string() + ":" +
                   target.authorization_token;
        case DownloadTargetKind::AuthorizedUri:
            return "uri:" + target.uri + ":" + target.authorization_token;
        case DownloadTargetKind::FileDescriptor:
            return "fd:" + std::to_string(target.file_descriptor) + ":" +
                   target.authorization_token;
    }
    return "unknown";
}

std::string hex64(std::uint64_t value) {
    std::ostringstream out;
    out << std::hex << std::setw(16) << std::setfill('0') << value;
    return out.str();
}

DownloadPublishResult publish_fail(std::string code, std::string message) {
    return {false, std::move(code), std::move(message)};
}

class StagedDownloadTargetSink final : public IDownloadTargetSink {
public:
    StagedDownloadTargetSink(DownloadTarget target,
                             std::shared_ptr<ITargetAuthority> authority,
                             TargetWriteMode mode,
                             std::filesystem::path staged_path)
        : target_(std::move(target)), authority_(std::move(authority)),
          mode_(mode), staged_path_(std::move(staged_path)) {
        if (mode_ == TargetWriteMode::RandomAccess) {
            // PositionedOutput requires an existing file opened in|out.
            std::ofstream create(staged_path_, std::ios::binary |
                                                  std::ios::trunc | std::ios::out);
            create.close();
            positioned_ = std::make_unique<PositionedOutput>(staged_path_);
        } else {
            sequential_.open(staged_path_, std::ios::binary | std::ios::trunc |
                                             std::ios::out);
        }
    }

    void write_at(std::uint64_t offset, const void* data, std::size_t size) override {
        reject_if_closed();
        std::string reason;
        if (!authority_->authorize(target_, reason)) {
            auth_revoked_ = true;
            throw std::runtime_error("authorization_revoked: " + reason);
        }
        if (offset > UINT64_MAX - size) {
            throw std::runtime_error("range_overflow");
        }
        if (target_.expected_size > 0 && offset + size > target_.expected_size) {
            throw std::runtime_error("size_limit_exceeded");
        }
        const auto space = std::filesystem::space(staged_path_.parent_path());
        if (space.available < size) {
            throw std::runtime_error("insufficient_space");
        }
        if (mode_ == TargetWriteMode::RandomAccess) {
            positioned_->write_at(offset, data, size);
            written_ = positioned_->written_bytes();
            return;
        }
        if (offset != written_) {
            throw std::runtime_error("non_sequential_write_unsupported");
        }
        if (size > 0) {
            sequential_.write(static_cast<const char*>(data),
                              static_cast<std::streamsize>(size));
            sequential_.flush();
            if (!sequential_) {
                throw std::runtime_error("staging_write_failed");
            }
        }
        written_ += size;
    }

    void flush_durable() override {
        reject_if_closed();
        if (positioned_) {
            positioned_->flush_durable();
        } else {
            sequential_.flush();
            if (!sequential_) {
                throw std::runtime_error("staging_flush_failed");
            }
        }
    }

    [[nodiscard]] Bytes written_bytes() const override {
        return positioned_ ? positioned_->written_bytes() : written_;
    }

    DownloadPublishResult publish() override {
        if (published_) return {true, "already_published", "target already published"};
        if (aborted_) return publish_fail("sink_aborted", "sink was aborted");
        std::string reason;
        if (auth_revoked_ || !authority_->authorize(target_, reason)) {
            return publish_fail("authorization_revoked",
                                "target authorization was revoked");
        }
        if (written_bytes() == 0) {
            return publish_fail("empty_staging",
                                "no staged bytes to publish");
        }
        if (target_.expected_size > 0 && written_bytes() < target_.expected_size) {
            return publish_fail("incomplete_bytes",
                                "staged bytes are smaller than expected_size");
        }
        try {
            flush_durable();
        } catch (const std::exception& error) {
            return publish_fail("flush_failed", error.what());
        }
        // Release OS handles before publication so Windows hosts can rename or
        // consume the staged file without a sharing violation.
        release_handles();
        auto result = authority_->publish(staged_path_, target_);
        if (!result.ok) {
            // Keep staged bytes for retry and never remove the user's target.
            reopen_handles();
            return result;
        }
        published_ = true;
        return result;
    }

    void abort() override {
        if (published_ || aborted_) return;
        release_handles();
        std::error_code ec;
        std::filesystem::remove(staged_path_, ec);
        aborted_ = true;
    }

    [[nodiscard]] bool is_published() const noexcept override { return published_; }
    [[nodiscard]] bool is_aborted() const noexcept override { return aborted_; }

private:
    void reject_if_closed() const {
        if (published_ || aborted_) {
            throw std::runtime_error("sink_closed");
        }
    }
    void release_handles() {
        positioned_.reset();
        if (sequential_.is_open()) sequential_.close();
    }
    void reopen_handles() {
        if (mode_ == TargetWriteMode::RandomAccess) {
            positioned_ = std::make_unique<PositionedOutput>(staged_path_);
        } else {
            sequential_.open(staged_path_, std::ios::binary | std::ios::out |
                                             std::ios::app);
        }
    }

    DownloadTarget target_;
    std::shared_ptr<ITargetAuthority> authority_;
    TargetWriteMode mode_ = TargetWriteMode::Sequential;
    std::filesystem::path staged_path_;
    std::unique_ptr<PositionedOutput> positioned_;
    std::ofstream sequential_;
    std::uint64_t written_ = 0;
    bool published_ = false;
    bool aborted_ = false;
    bool auth_revoked_ = false;
};

} // namespace

const char* download_target_kind_name(DownloadTargetKind kind) noexcept {
    switch (kind) {
        case DownloadTargetKind::FilePath: return "file_path";
        case DownloadTargetKind::AuthorizedUri: return "authorized_uri";
        case DownloadTargetKind::FileDescriptor: return "file_descriptor";
    }
    return "unknown";
}

bool DefaultTargetAuthority::authorize(const DownloadTarget& target,
                                       std::string& reason_code) const {
    switch (target.kind) {
        case DownloadTargetKind::FilePath:
            if (target.path.empty()) {
                reason_code = "empty_target_path";
                return false;
            }
            return true;
        case DownloadTargetKind::AuthorizedUri:
        case DownloadTargetKind::FileDescriptor:
            reason_code = "host_authority_required";
            return false;
    }
    reason_code = "unknown_target_kind";
    return false;
}

TargetCapabilities DefaultTargetAuthority::capabilities(
    const DownloadTarget& target) const {
    if (target.kind == DownloadTargetKind::FilePath) {
        return {true, true, true};
    }
    return {false, false, true};
}

std::filesystem::path DefaultTargetAuthority::staging_path(
    const DownloadTarget& target,
    const std::filesystem::path& staging_root) const {
    const std::string suffix =
        hex64(fnv1a(target_identity(target))) + ".part";
    return staging_root / ("falcon-stage-" + suffix);
}

DownloadPublishResult DefaultTargetAuthority::publish(
    const std::filesystem::path& staged_path,
    const DownloadTarget& target) {
    std::string reason;
    if (!authorize(target, reason)) {
        return publish_fail(reason, "authorization denied at publish");
    }
    std::error_code ec;
    if (std::filesystem::exists(target.path, ec) && !target.allow_replace) {
        return publish_fail("target_exists",
                            "existing target requires explicit allow_replace");
    }
    std::filesystem::create_directories(target.path.parent_path(), ec);
    if (ec) return publish_fail("publish_dir_failed", ec.message());
    std::filesystem::rename(staged_path, target.path, ec);
    if (ec) {
        // Cross-device fallback: copy first, remove staged only after success.
        std::filesystem::copy_file(staged_path, target.path,
                                   std::filesystem::copy_options::overwrite_existing,
                                   ec);
        if (ec) return publish_fail("publish_failed", ec.message());
        std::filesystem::remove(staged_path, ec);
    }
    return {true, "published", "target published atomically"};
}

TargetSinkCreation make_download_target_sink(
    const DownloadTarget& target,
    std::shared_ptr<ITargetAuthority> authority,
    const std::filesystem::path& staging_root) {
    TargetSinkCreation creation;
    if (!authority) {
        creation.reason_code = "missing_authority";
        return creation;
    }
    std::string reason;
    if (!authority->authorize(target, reason)) {
        creation.reason_code = reason.empty() ? "authorization_denied" : reason;
        return creation;
    }
    const auto caps = authority->capabilities(target);
    if (!caps.stage_and_publish) {
        creation.reason_code = "staging_unsupported";
        return creation;
    }
    if (caps.random_write && !caps.seekable) {
        creation.reason_code = "inconsistent_capabilities";
        return creation;
    }
    std::error_code ec;
    std::filesystem::create_directories(staging_root, ec);
    if (ec) {
        creation.reason_code = "staging_dir_failed";
        return creation;
    }
    const auto staged_path = authority->staging_path(target, staging_root);
    if (staged_path.empty() || !staged_path.has_parent_path()) {
        creation.reason_code = "invalid_staging_path";
        return creation;
    }
    std::filesystem::create_directories(staged_path.parent_path(), ec);
    if (ec) {
        creation.reason_code = "staging_dir_failed";
        return creation;
    }
    // A stale staging file belongs to a previous attempt and is never the user's target.
    std::filesystem::remove(staged_path, ec);
    creation.mode = (caps.random_write && caps.seekable)
                        ? TargetWriteMode::RandomAccess
                        : TargetWriteMode::Sequential;
    creation.sink = std::make_unique<StagedDownloadTargetSink>(
        target, std::move(authority), creation.mode, staged_path);
    return creation;
}

} // namespace falcon
