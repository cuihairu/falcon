/**
 * @file partial_share_manager.cpp
 * @brief MED-009 verified partial-range announcement and retraction
 */

#include <falcon/media/partial_share_manager.hpp>

#include <algorithm>
#include <map>
#include <tuple>

namespace falcon::media {

namespace {

PartialShareDecision reject(PartialShareReject reason, const std::string& msg,
                            int rpc_code = 0) {
    PartialShareDecision d;
    d.reason = reason;
    d.message = msg;
    d.rpc_code = rpc_code;
    return d;
}

} // namespace

PartialShareManager::PartialShareManager(MediaSwarmClient& client,
                                         PartialShareConfig config)
    : client_(client), config_(config) {}

std::string PartialShareManager::key(const std::string& content_id,
                                     ContentVersion version,
                                     ChunkIndex chunk_index) {
    return content_id + ":" + std::to_string(version) + ":" +
           std::to_string(chunk_index);
}

PartialShareDecision PartialShareManager::announce_range(
    const ContentManifest& manifest,
    ChunkIndex chunk_index,
    const MediaIdentity& identity,
    const ChunkVerifier& verifier,
    const MediaAccessRegistry& access,
    std::uint64_t now_epoch) {
    const auto validation = validate_content_manifest(manifest, now_epoch);
    if (!validation.ok()) {
        ++denial_count_;
        return reject(validation.error == ManifestError::ExpiredVersion
                          ? PartialShareReject::ExpiredManifest
                          : PartialShareReject::InvalidManifest,
                      validation.message);
    }
    if (chunk_index >= manifest.chunks.size()) {
        ++denial_count_;
        return reject(PartialShareReject::ChunkOutOfRange,
                      "chunk index out of manifest range");
    }
    const auto& chunk = manifest.chunks[chunk_index];
    if (chunk.length < manifest.total_size && !config_.allow_partial_ranges) {
        ++denial_count_;
        return reject(PartialShareReject::PartialRangesDisabled,
                      "partial ranges are disabled");
    }
    if (!verifier.may_announce(manifest.content_id, manifest.version,
                               chunk_index, now_epoch, true)) {
        ++denial_count_;
        return reject(PartialShareReject::NotVerified,
                      "chunk is not locally verified");
    }
    const auto share = access.check_share(identity, manifest.content_id,
                                          now_epoch);
    if (!share.ok()) {
        ++denial_count_;
        return reject(PartialShareReject::ShareNotAuthorized, share.reason);
    }
    const std::string entry_key =
        key(manifest.content_id, manifest.version, chunk_index);
    if (std::any_of(active_.begin(), active_.end(),
                    [&](const Entry& e) { return key(e.range.content_id,
                                                     e.range.version,
                                                     e.range.chunk_index) ==
                                                 entry_key; })) {
        ++denial_count_;
        return reject(PartialShareReject::AlreadyAnnounced,
                      "range is already announced");
    }
    if (config_.max_announced_chunks > 0 &&
        active_.size() >= config_.max_announced_chunks) {
        ++denial_count_;
        return reject(PartialShareReject::CapacityExhausted,
                      "announcement capacity exhausted; evict first");
    }

    nlohmann::json result;
    const auto err = client_.announce_chunk(manifest, chunk_index, true, true,
                                            now_epoch, &result);
    if (!err.ok()) {
        ++denial_count_;
        return reject(PartialShareReject::AnnounceRpcFailed, err.message,
                      err.code);
    }
    Entry entry;
    entry.range.content_id = manifest.content_id;
    entry.range.version = manifest.version;
    entry.range.chunk_index = chunk_index;
    entry.range.offset = chunk.offset;
    entry.range.length = chunk.length;
    entry.range.sha256 = chunk.sha256;
    entry.range.expires_at_epoch = manifest.expires_at_epoch;
    entry.range.sequence = next_sequence_++;
    active_.push_back(std::move(entry));
    return reject(PartialShareReject::Ok, "announced");
}

bool PartialShareManager::retract_entry(const std::string& entry_key) {
    const auto it = std::find_if(active_.begin(), active_.end(),
                                 [&](const Entry& e) {
                                     return key(e.range.content_id,
                                                e.range.version,
                                                e.range.chunk_index) ==
                                            entry_key;
                                 });
    if (it == active_.end()) {
        return false;
    }
    const auto err = client_.retract_chunk(it->range.sha256, nullptr);
    if (!err.ok()) {
        it->retract_failed = true;
        ++retraction_failure_count_;
        return false;
    }
    active_.erase(it);
    ++retracted_count_;
    return true;
}

bool PartialShareManager::retract_range(const std::string& content_id,
                                        ContentVersion version,
                                        ChunkIndex chunk_index) {
    return retract_entry(key(content_id, version, chunk_index));
}

std::size_t PartialShareManager::sweep_expired_or_revoked(
    std::uint64_t now_epoch,
    const ChunkVerifier& verifier,
    const MediaAccessRegistry& access,
    const MediaIdentity& identity) {
    std::vector<std::string> to_retract;
    for (const auto& entry : active_) {
        const auto& r = entry.range;
        const bool expired = now_epoch >= r.expires_at_epoch;
        const bool unverified =
            !verifier.is_deliverable_to_player(r.content_id, r.version,
                                               r.chunk_index, now_epoch);
        const bool unauthorized =
            !access.check_share(identity, r.content_id, now_epoch).ok();
        if (expired || unverified || unauthorized) {
            to_retract.push_back(
                key(r.content_id, r.version, r.chunk_index));
        }
    }
    std::size_t retracted = 0;
    for (const auto& k : to_retract) {
        if (retract_entry(k)) {
            ++retracted;
        }
    }
    return retracted;
}

std::size_t PartialShareManager::evict_oldest(std::size_t count) {
    std::vector<std::pair<std::uint64_t, std::string>> ordered;
    ordered.reserve(active_.size());
    for (const auto& entry : active_) {
        ordered.emplace_back(entry.range.sequence,
                             key(entry.range.content_id, entry.range.version,
                                 entry.range.chunk_index));
    }
    std::sort(ordered.begin(), ordered.end());
    std::size_t retracted = 0;
    for (const auto& item : ordered) {
        if (retracted >= count) {
            break;
        }
        if (retract_entry(item.second)) {
            ++retracted;
        }
    }
    return retracted;
}

std::vector<AnnouncedRange> PartialShareManager::active_ranges() const {
    std::vector<AnnouncedRange> out;
    out.reserve(active_.size());
    for (const auto& entry : active_) {
        out.push_back(entry.range);
    }
    std::sort(out.begin(), out.end(), [](const AnnouncedRange& a,
                                         const AnnouncedRange& b) {
        return a.sequence < b.sequence;
    });
    return out;
}

} // namespace falcon::media
