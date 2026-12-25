/**
 * @file nas_task_client.hpp
 * @brief NAS daemon task surface with signed device claims (todo NAS-014)
 *
 * Talks to a NAS node's falcon-daemon over JSON-RPC, attaching a fresh signed
 * device claim (NasClaimSigner) to every call so the remote daemon's strong
 * identity gate and capability table decide authorization. The client itself
 * never caches task state and never bypasses the remote gate: a device the
 * remote side has not granted simply gets -32002 back, surfaced as an error.
 *
 * @author Falcon Team
 * @date 2026-12-26
 */

#pragma once

#include <QString>

#include <optional>
#include <string>
#include <vector>

namespace falcon::desktop {

class NasClaimSigner;

/// One remote task row as the panel displays it.
struct NasTaskEntry {
    QString gid;
    QString name;
    QString status;           // daemon status string ("active"/"waiting"/"paused"/...)
    qint64 total_bytes = 0;
    qint64 completed_bytes = 0;
};

/// Result of one client call; error is empty on success.
template <typename T>
struct NasTaskResult {
    T value{};
    QString error;
    bool ok() const { return error.isEmpty(); }
};

/// Panel-facing client seam: the dialog only ever sees this interface, so
/// tests can drive it with a fake while production uses NasTaskClient.
class INasTaskClient {
public:
    virtual ~INasTaskClient() = default;
    virtual NasTaskResult<std::vector<NasTaskEntry>> list_tasks() const = 0;
    virtual NasTaskResult<bool> pause_task(const QString& gid) const = 0;
    virtual NasTaskResult<bool> resume_task(const QString& gid) const = 0;
    virtual NasTaskResult<bool> remove_task(const QString& gid) const = 0;
    virtual QString device_fingerprint() const = 0;
};

class NasTaskClient : public INasTaskClient {
public:
    /// `signer` must outlive the client; when null or not ready, calls fail
    /// fast with an identity error rather than sending an unclaimed request.
    NasTaskClient(QString endpoint, QString secret, const NasClaimSigner* signer);

    NasTaskResult<std::vector<NasTaskEntry>> list_tasks() const override;
    NasTaskResult<bool> pause_task(const QString& gid) const override;
    NasTaskResult<bool> resume_task(const QString& gid) const override;
    NasTaskResult<bool> remove_task(const QString& gid) const override;

    /// Fingerprint the claims authenticate as (for panel display).
    QString device_fingerprint() const override;

private:
    QString endpoint_;
    QString secret_;
    const NasClaimSigner* signer_;  // not owned
};

} // namespace falcon::desktop
