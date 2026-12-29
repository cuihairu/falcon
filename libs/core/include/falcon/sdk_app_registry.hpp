/**
 * @file sdk_app_registry.hpp
 * @brief SDK-013 traceable application registration, disable and org ownership
 *
 * Maintains the authoritative app -> organization mapping and an append-only,
 * checksummed audit journal. Disabling, re-enabling and organization transfer
 * always produce a structured audit event with actor, reason, revision and
 * from/to organization, so ownership history is reconstructible after restart.
 */
#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace falcon {

enum class SdkAppStatus : std::uint8_t {
    Active,
    Disabled,
};

enum class SdkAppEventKind : std::uint8_t {
    Registered,
    Disabled,
    Reenabled,
    OrganizationChanged,
};

struct SdkAppRecord {
    std::string app_id;
    std::string organization_id;
    std::string display_name;
    SdkAppStatus status = SdkAppStatus::Active;
    std::uint64_t revision = 0;
    std::uint64_t updated_at_epoch = 0;
};

struct SdkAppAuditEvent {
    std::uint64_t sequence = 0;
    std::string app_id;
    SdkAppEventKind kind = SdkAppEventKind::Registered;
    std::string from_organization_id;
    std::string to_organization_id;
    std::string actor;
    std::string reason;
    std::uint64_t timestamp_epoch = 0;
    std::uint64_t revision = 0;
    SdkAppStatus initial_status = SdkAppStatus::Active;
};

class SdkAppRegistry {
public:
    explicit SdkAppRegistry(std::filesystem::path journal_path = {});

    bool register_app(const SdkAppRecord& record, const std::string& actor,
                      std::uint64_t now_epoch, std::string& error);
    bool set_disabled(const std::string& app_id, bool disabled,
                      const std::string& actor, std::uint64_t now_epoch,
                      const std::string& reason, std::string& error);
    bool change_organization(const std::string& app_id,
                             const std::string& new_organization_id,
                             const std::string& actor,
                             std::uint64_t now_epoch,
                             const std::string& reason, std::string& error);

    [[nodiscard]] bool get(const std::string& app_id, SdkAppRecord& out) const;
    [[nodiscard]] bool active_in_organization(const std::string& app_id,
                                              const std::string& organization_id) const;
    [[nodiscard]] std::vector<SdkAppRecord> apps() const;
    [[nodiscard]] std::vector<SdkAppAuditEvent> audit_events(
        const std::string& app_id = {}) const;
    [[nodiscard]] std::size_t torn_tail_bytes() const noexcept {
        return torn_tail_bytes_;
    }

private:
    bool append_event(const SdkAppAuditEvent& event, std::string& error);
    void load();

    std::filesystem::path journal_path_;
    std::map<std::string, SdkAppRecord> apps_;
    std::vector<SdkAppAuditEvent> events_;
    std::size_t torn_tail_bytes_ = 0;
};

const char* sdk_app_event_kind_name(SdkAppEventKind kind) noexcept;

} // namespace falcon
