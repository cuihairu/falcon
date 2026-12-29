/**
 * @file versioned_manifest_catalog.hpp
 * @brief MED-003 Content 清单层：版本注册、不可变性与过期裁决
 *
 * 复用 Content 清单的边界/摘要校验，拒绝范围重叠、缺口、过期版本、
 * 旧版本回滚、同版本不同内容与跨发行方篡改；不依赖 Stream/Cache/Swarm/播放策略。
 */
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>

#include <falcon/media/content_manifest.hpp>

namespace falcon::media {

enum class ManifestRegisterError {
    Ok,
    InvalidManifest,
    VersionConflict,
    OlderVersion,
    ExpiredAtRegistration,
    IssuerMismatch,
};

struct ManifestRegisterResult {
    ManifestRegisterError error = ManifestRegisterError::Ok;
    std::string message;

    bool ok() const { return error == ManifestRegisterError::Ok; }
};

/// 规范化内容指纹（非加密摘要，仅用于检测同版本内容被篡改）。
std::string manifest_fingerprint(const ContentManifest& manifest);

class VersionedManifestCatalog {
public:
    ManifestRegisterResult register_manifest(const ContentManifest& manifest,
                                             std::uint64_t now_epoch);

    /// 仅返回指定版本且未过期的清单；过期或不存在返回 nullptr。
    const ContentManifest* find_manifest(const std::string& content_id,
                                         ContentVersion version,
                                         std::uint64_t now_epoch) const;

    /// 返回未过期的最高版本；没有有效版本时返回 0。
    ContentVersion latest_version(const std::string& content_id,
                                  std::uint64_t now_epoch) const;

    bool is_version_current(const std::string& content_id,
                            ContentVersion version,
                            std::uint64_t now_epoch) const;

    std::size_t manifest_count() const;

private:
    struct Record {
        ContentManifest manifest;
        std::string fingerprint;
    };
    std::map<std::string, std::map<ContentVersion, Record>> records_;
};

} // namespace falcon::media
