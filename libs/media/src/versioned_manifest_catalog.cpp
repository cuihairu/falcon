#include <falcon/media/versioned_manifest_catalog.hpp>

#include <utility>

namespace falcon::media {

std::string manifest_fingerprint(const ContentManifest& manifest) {
    std::string text;
    text.reserve(128 + manifest.chunks.size() * 96);
    text.append(manifest.issuer).push_back('|');
    text.append(manifest.content_id).push_back('|');
    text.append(std::to_string(manifest.version)).push_back('|');
    text.append(std::to_string(manifest.total_size)).push_back('|');
    text.append(std::to_string(manifest.expires_at_epoch)).push_back('|');
    for (const auto& chunk : manifest.chunks) {
        text.append(std::to_string(chunk.index)).push_back(':');
        text.append(std::to_string(chunk.offset)).push_back(':');
        text.append(std::to_string(chunk.length)).push_back(':');
        text.append(chunk.sha256).push_back(';');
    }
    return text;
}

ManifestRegisterResult VersionedManifestCatalog::register_manifest(
    const ContentManifest& manifest, std::uint64_t now_epoch) {
    const auto validation = validate_content_manifest(manifest, now_epoch);
    if (!validation.ok()) {
        if (validation.error == ManifestError::ExpiredVersion) {
            return {ManifestRegisterError::ExpiredAtRegistration, validation.message};
        }
        return {ManifestRegisterError::InvalidManifest, validation.message};
    }

    auto& versions = records_[manifest.content_id];
    if (!versions.empty() && versions.begin()->second.manifest.issuer != manifest.issuer) {
        return {ManifestRegisterError::IssuerMismatch,
                "content_id already registered by a different issuer: " +
                    versions.begin()->second.manifest.issuer};
    }

    const auto fingerprint = manifest_fingerprint(manifest);
    const auto it = versions.lower_bound(manifest.version);
    if (it != versions.end() && it->first == manifest.version) {
        if (it->second.fingerprint != fingerprint) {
            return {ManifestRegisterError::VersionConflict,
                    "same version registered with different content"};
        }
        return {}; // idempotent re-registration
    }
    if (it != versions.end() && it->first > manifest.version) {
        return {ManifestRegisterError::OlderVersion,
                "version is older than the newest registered version"};
    }
    versions.emplace(manifest.version, Record{manifest, fingerprint});
    return {};
}

const ContentManifest* VersionedManifestCatalog::find_manifest(
    const std::string& content_id, ContentVersion version, std::uint64_t now_epoch) const {
    const auto content = records_.find(content_id);
    if (content == records_.end()) return nullptr;
    const auto it = content->second.find(version);
    if (it == content->second.end()) return nullptr;
    if (it->second.manifest.expires_at_epoch <= now_epoch) return nullptr;
    return &it->second.manifest;
}

ContentVersion VersionedManifestCatalog::latest_version(
    const std::string& content_id, std::uint64_t now_epoch) const {
    const auto content = records_.find(content_id);
    if (content == records_.end()) return 0;
    for (auto it = content->second.rbegin(); it != content->second.rend(); ++it) {
        if (it->second.manifest.expires_at_epoch > now_epoch) return it->first;
    }
    return 0;
}

bool VersionedManifestCatalog::is_version_current(
    const std::string& content_id, ContentVersion version, std::uint64_t now_epoch) const {
    return version != 0 && version == latest_version(content_id, now_epoch);
}

std::size_t VersionedManifestCatalog::manifest_count() const {
    std::size_t total = 0;
    for (const auto& entry : records_) total += entry.second.size();
    return total;
}

} // namespace falcon::media
