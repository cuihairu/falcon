/**
 * @file remote_catalog_browser.cpp
 * @brief PLUGCAT-002 remote catalog trust-root manager and browser
 */

#include "falcon/drives/remote_catalog_browser.hpp"

#include <nlohmann/json.hpp>

#include <openssl/evp.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdint>
#include <fstream>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

namespace falcon::drives {
namespace {

using Json = nlohmann::json;

constexpr int kMaxCatalogAgeDays = 30;
constexpr int kClockSkewDays = 1;
constexpr std::int64_t kSecondsPerDay = 86400;

const std::map<std::string, std::string> kStatusNames = {
    {"ok", "ok"},
    {"fetch_failed", "fetch_failed"},
    {"invalid_document", "invalid_document"},
    {"invalid_signature", "invalid_signature"},
    {"expired", "expired"},
    {"clock_anomaly", "clock_anomaly"},
    {"untrusted_publisher", "untrusted_publisher"},
    {"revoked_key", "revoked_key"},
};

bool hex_value(char c, unsigned& out) {
    if (c >= '0' && c <= '9') { out = static_cast<unsigned>(c - '0'); return true; }
    if (c >= 'a' && c <= 'f') { out = static_cast<unsigned>(c - 'a' + 10); return true; }
    return false;
}

bool is_hex(const std::string& text, std::size_t length) {
    if (text.size() != length) return false;
    unsigned ignored = 0u;
    for (char c : text) {
        if (!hex_value(c, ignored)) return false;
    }
    return true;
}

bool unhex(const std::string& text, std::string& out) {
    if (text.size() % 2u != 0u) return false;
    out.clear();
    out.reserve(text.size() / 2u);
    for (std::size_t i = 0; i < text.size(); i += 2u) {
        unsigned hi = 0u;
        unsigned lo = 0u;
        if (!hex_value(text[i], hi) || !hex_value(text[i + 1], lo)) return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

bool valid_id(const std::string& text) {
    if (text.size() < 3u || text.size() > 64u) return false;
    const char first = text.front();
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) return false;
    for (char c : text) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool valid_key_id(const std::string& text) {
    if (text.compare(0u, 8u, "ed25519:") != 0) return false;
    const std::string tail = text.substr(8u);
    if (tail.empty() || tail.size() > 64u) return false;
    const char first = tail.front();
    if (!((first >= 'a' && first <= 'z') || (first >= '0' && first <= '9'))) return false;
    for (char c : tail) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok) return false;
    }
    return true;
}

bool valid_semver(const std::string& text,
                  std::array<std::uint64_t, 3>& parts) {
    std::size_t pos = 0u;
    for (std::size_t i = 0; i < 3u; ++i) {
        if (pos >= text.size() || text[pos] < '0' || text[pos] > '9') return false;
        std::uint64_t value = 0u;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            const std::uint64_t digit = static_cast<std::uint64_t>(text[pos] - '0');
            if (value > (std::numeric_limits<std::uint64_t>::max() - digit) / 10u) return false;
            value = value * 10u + digit;
            ++pos;
        }
        parts[i] = value;
        if (i < 2u) {
            if (pos >= text.size() || text[pos] != '.') return false;
            ++pos;
        }
    }
    return pos == text.size();
}

bool valid_version_constraint(const std::string& constraint) {
    if (constraint.empty()) return false;
    std::size_t pos = 0u;
    while (pos < constraint.size()) {
        std::size_t end = constraint.find(',', pos);
        if (end == std::string::npos) end = constraint.size();
        std::string part = constraint.substr(pos, end - pos);
        while (!part.empty() && part.front() == ' ') part.erase(part.begin());
        while (!part.empty() && part.back() == ' ') part.pop_back();
        std::string bound;
        if (part.compare(0u, 2u, ">=") == 0 || part.compare(0u, 2u, "<=") == 0) {
            bound = part.substr(2u);
        } else if (!part.empty() && (part.front() == '>' || part.front() == '<' ||
                                     part.front() == '=')) {
            bound = part.substr(1u);
        } else {
            return false;
        }
        std::array<std::uint64_t, 3> ignored{};
        if (!valid_semver(bound, ignored)) return false;
        pos = (end == constraint.size()) ? end : end + 1u;
    }
    return true;
}

bool version_satisfies(const std::string& version, const std::string& constraint) {
    std::array<std::uint64_t, 3> v{};
    if (!valid_semver(version, v)) return false;
    std::size_t pos = 0u;
    while (pos < constraint.size()) {
        std::size_t end = constraint.find(',', pos);
        if (end == std::string::npos) end = constraint.size();
        std::string part = constraint.substr(pos, end - pos);
        while (!part.empty() && part.front() == ' ') part.erase(part.begin());
        while (!part.empty() && part.back() == ' ') part.pop_back();
        std::string op;
        if (part.compare(0u, 2u, ">=") == 0 || part.compare(0u, 2u, "<=") == 0) {
            op = part.substr(0u, 2u);
            part = part.substr(2u);
        } else if (!part.empty() && (part.front() == '>' || part.front() == '<' ||
                                     part.front() == '=')) {
            op = part.substr(0u, 1u);
            part = part.substr(1u);
        } else {
            return false;
        }
        std::array<std::uint64_t, 3> bound{};
        if (!valid_semver(part, bound)) return false;
        const int cmp = (v[0] != bound[0]) ? (v[0] < bound[0] ? -1 : 1)
                      : (v[1] != bound[1]) ? (v[1] < bound[1] ? -1 : 1)
                      : (v[2] != bound[2]) ? (v[2] < bound[2] ? -1 : 1) : 0;
        const bool ok = (op == ">=" && cmp >= 0) || (op == "<=" && cmp <= 0) ||
                        (op == ">" && cmp > 0) || (op == "<" && cmp < 0) ||
                        (op == "=" && cmp == 0);
        if (!ok) return false;
        pos = (end == constraint.size()) ? end : end + 1u;
    }
    return true;
}

std::int64_t days_from_civil(std::int64_t y, unsigned m, unsigned d) {
    y -= (m <= 2u) ? 1 : 0;
    const std::int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = static_cast<unsigned>(y - era * 400);
    const unsigned doy = (153u * (m + (m > 2u ? static_cast<unsigned>(-3) : 9u)) + 2u) / 5u + d - 1u;
    const unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

bool parse_iso_epoch(const std::string& text, std::int64_t& epoch) {
    if (text.size() < 20u || text[4] != '-' || text[7] != '-' ||
        text[10] != 'T' || text[13] != ':' || text[16] != ':') return false;
    auto digits = [](const std::string& s, std::size_t at, std::size_t len, int& out) {
        out = 0;
        for (std::size_t i = 0; i < len; ++i) {
            if (at + i >= s.size() || s[at + i] < '0' || s[at + i] > '9') return false;
            out = out * 10 + (s[at + i] - '0');
        }
        return true;
    };
    int year = 0, month = 0, day = 0, hour = 0, minute = 0, second = 0;
    if (!digits(text, 0u, 4u, year) || !digits(text, 5u, 2u, month) ||
        !digits(text, 8u, 2u, day) || !digits(text, 11u, 2u, hour) ||
        !digits(text, 14u, 2u, minute) || !digits(text, 17u, 2u, second)) return false;
    if (month < 1 || month > 12 || day < 1 || day > 31 ||
        hour > 23 || minute > 59 || second > 60) return false;
    std::size_t pos = 19u;
    if (pos < text.size() && text[pos] == '.') {
        ++pos;
        bool any = false;
        while (pos < text.size() && text[pos] >= '0' && text[pos] <= '9') {
            any = true;
            ++pos;
        }
        if (!any) return false;
    }
    std::int64_t offset_seconds = 0;
    if (pos >= text.size()) return false;
    if (text[pos] == 'Z') {
        ++pos;
    } else if (text[pos] == '+' || text[pos] == '-') {
        const int sign = (text[pos] == '+') ? 1 : -1;
        ++pos;
        int off_h = 0, off_m = 0;
        if (!digits(text, pos, 2u, off_h)) return false;
        pos += 2u;
        if (pos >= text.size() || text[pos] != ':') return false;
        ++pos;
        if (!digits(text, pos, 2u, off_m)) return false;
        pos += 2u;
        if (off_h > 23 || off_m > 59) return false;
        offset_seconds = sign * (off_h * 3600 + off_m * 60);
    } else {
        return false;
    }
    if (pos != text.size()) return false;
    const std::int64_t days = days_from_civil(year, static_cast<unsigned>(month),
                                              static_cast<unsigned>(day));
    epoch = days * kSecondsPerDay + hour * 3600 + minute * 60 + second - offset_seconds;
    return true;
}

bool canonicalize_value(const Json& value) {
    if (value.is_number_float()) return false;
    if (value.is_object()) {
        for (auto it = value.begin(); it != value.end(); ++it) {
            if (!canonicalize_value(it.value())) return false;
        }
    } else if (value.is_array()) {
        for (const auto& item : value) {
            if (!canonicalize_value(item)) return false;
        }
    }
    return true;
}

bool field_string(const Json& obj, const char* key, std::string& out) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_string()) return false;
    out = it->get<std::string>();
    return true;
}

bool field_uint(const Json& obj, const char* key, std::uint64_t& out) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_number_unsigned()) return false;
    out = it->get<std::uint64_t>();
    return true;
}

bool string_array(const Json& obj, const char* key, std::vector<std::string>& out) {
    auto it = obj.find(key);
    if (it == obj.end() || !it->is_array()) return false;
    out.clear();
    for (const auto& item : *it) {
        if (!item.is_string()) return false;
        out.push_back(item.get<std::string>());
    }
    return true;
}

bool check_required(const Json& obj, const std::vector<const char*>& keys) {
    for (const char* key : keys) {
        if (obj.find(key) == obj.end()) return false;
    }
    return true;
}

CatalogBrowseResult reject(CatalogBrowseResult::Status status,
                           const std::string& code,
                           const std::string& message) {
    CatalogBrowseResult out;
    out.status = status;
    out.reason_code = code;
    out.message = message;
    return out;
}

struct KeyEntry {
    std::string publisher_id;
    std::string key_id;
    std::string public_key;
    std::vector<std::string> catalog_ids;
    std::int64_t not_before = 0;
    std::int64_t not_after = 0;
    std::string status;
    std::int64_t revoked_at = 0;
    std::string successor_key_id;
};

struct TrustRootDoc {
    std::string root_id;
    std::string root_public_key;
    std::vector<KeyEntry> keys;
};

bool parse_trust_root(const std::string& root_json,
                      TrustRootDoc& doc,
                      std::string& error) {
    Json parsed = Json::parse(root_json, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        error = "invalid_json";
        return false;
    }
    if (!check_required(parsed, {"schema_version", "root_id", "root_public_key",
                                 "signature", "keys"})) {
        error = "missing_trust_root_fields";
        return false;
    }
    if (!parsed["schema_version"].is_number_integer() ||
        parsed["schema_version"].get<std::int64_t>() != 1) {
        error = "unsupported_trust_root_version";
        return false;
    }
    std::string signature;
    if (!field_string(parsed, "root_id", doc.root_id) || !valid_id(doc.root_id)) {
        error = "bad_root_id";
        return false;
    }
    if (!field_string(parsed, "root_public_key", doc.root_public_key) ||
        !is_hex(doc.root_public_key, 64u)) {
        error = "bad_root_public_key";
        return false;
    }
    if (!field_string(parsed, "signature", signature) || !is_hex(signature, 128u)) {
        error = "bad_trust_root_signature_format";
        return false;
    }
    const auto& keys = parsed["keys"];
    if (!keys.is_array() || keys.empty()) {
        error = "empty_trust_root_keys";
        return false;
    }
    Json unsigned_doc = parsed;
    unsigned_doc.erase("signature");
    if (!canonicalize_value(unsigned_doc)) {
        error = "non_canonical_number";
        return false;
    }
    const std::string canonical = unsigned_doc.dump(-1, ' ', false,
                                                    Json::error_handler_t::strict);
    if (!catalog_verify_ed25519(canonical, doc.root_public_key, signature)) {
        error = "bad_trust_root_signature";
        return false;
    }
    std::set<std::pair<std::string, std::string>> seen_pairs;
    std::set<std::string> seen_public_keys;
    std::set<std::pair<std::string, std::string>> all_pairs;
    int active_count = 0;
    doc.keys.clear();
    for (const auto& item : keys) {
        if (!item.is_object() ||
            !check_required(item, {"publisher_id", "key_id", "public_key",
                                   "catalog_ids", "not_before", "not_after", "status"})) {
            error = "bad_key_entry";
            return false;
        }
        KeyEntry key;
        if (!field_string(item, "publisher_id", key.publisher_id) ||
            !valid_id(key.publisher_id) ||
            !field_string(item, "key_id", key.key_id) ||
            !valid_key_id(key.key_id) ||
            !field_string(item, "public_key", key.public_key) ||
            !is_hex(key.public_key, 64u) ||
            !string_array(item, "catalog_ids", key.catalog_ids) ||
            key.catalog_ids.empty()) {
            error = "bad_key_identity";
            return false;
        }
        for (const auto& cat : key.catalog_ids) {
            if (cat != "*" && !valid_id(cat)) {
                error = "bad_catalog_ids";
                return false;
            }
        }
        std::string nb, na;
        if (!field_string(item, "not_before", nb) ||
            !field_string(item, "not_after", na) ||
            !parse_iso_epoch(nb, key.not_before) ||
            !parse_iso_epoch(na, key.not_after) ||
            key.not_before >= key.not_after) {
            error = "bad_key_validity";
            return false;
        }
        if (!field_string(item, "status", key.status) ||
            (key.status != "active" && key.status != "revoked")) {
            error = "bad_key_status";
            return false;
        }
        if (key.status == "active") {
            ++active_count;
        } else {
            std::string revoked_at;
            if (!field_string(item, "revoked_at", revoked_at) ||
                !parse_iso_epoch(revoked_at, key.revoked_at) ||
                key.revoked_at < key.not_before || key.revoked_at > key.not_after) {
                error = "bad_revoked_at";
                return false;
            }
        }
        auto succ = item.find("successor_key_id");
        if (succ != item.end()) {
            if (!succ->is_string() ||
                !valid_key_id(succ->get<std::string>())) {
                error = "bad_successor_key_id";
                return false;
            }
            key.successor_key_id = succ->get<std::string>();
        }
        const auto pair = std::make_pair(key.publisher_id, key.key_id);
        if (!seen_pairs.insert(pair).second || !seen_public_keys.insert(key.public_key).second) {
            error = "duplicate_trust_root_key";
            return false;
        }
        all_pairs.insert(pair);
        doc.keys.push_back(std::move(key));
    }
    if (active_count == 0) {
        error = "no_active_trust_root_key";
        return false;
    }
    for (const auto& key : doc.keys) {
        if (!key.successor_key_id.empty() &&
            all_pairs.count(std::make_pair(key.publisher_id, key.successor_key_id)) == 0u) {
            error = "unknown_successor_key";
            return false;
        }
    }
    error.clear();
    return true;
}

bool authorized_by_root(const TrustRootDoc& root,
                        const std::string& publisher_id,
                        const std::string& key_id,
                        const std::string& public_key,
                        const std::string& catalog_id,
                        std::int64_t now,
                        std::string& reason_code) {
    const KeyEntry* match = nullptr;
    bool publisher_known = false;
    for (const auto& key : root.keys) {
        if (key.publisher_id == publisher_id) {
            publisher_known = true;
            if (key.key_id == key_id) match = &key;
        }
    }
    if (match == nullptr) {
        reason_code = publisher_known ? "unauthorized_key" : "untrusted_publisher";
        return false;
    }
    if (match->public_key != public_key) {
        reason_code = "unauthorized_key";
        return false;
    }
    const bool catalog_allowed =
        std::find(match->catalog_ids.begin(), match->catalog_ids.end(), catalog_id) !=
            match->catalog_ids.end() ||
        std::find(match->catalog_ids.begin(), match->catalog_ids.end(), "*") !=
            match->catalog_ids.end();
    if (!catalog_allowed) {
        reason_code = "unauthorized_catalog";
        return false;
    }
    if (match->status == "revoked") {
        reason_code = "revoked_key";
        return false;
    }
    if (now < match->not_before) {
        reason_code = "not_yet_valid";
        return false;
    }
    if (now > match->not_after) {
        reason_code = "expired_key";
        return false;
    }
    if (!match->successor_key_id.empty()) {
        const KeyEntry* succ = nullptr;
        for (const auto& key : root.keys) {
            if (key.publisher_id == publisher_id &&
                key.key_id == match->successor_key_id) {
                succ = &key;
                break;
            }
        }
        if (succ == nullptr || succ->not_before > match->not_after) {
            reason_code = "rotation_gap";
            return false;
        }
    }
    reason_code = "ok";
    return true;
}

const std::set<std::string> kMinBaseFields = {
    "schema_version", "catalog_id", "channel", "publisher",
    "critical_fields", "revocations", "releases",
};
const std::set<std::string> kKnownBaseFields = {
    "schema_version", "catalog_id", "channel", "publisher",
    "critical_fields", "revocations", "releases", "signature", "updated_at",
};
const std::set<std::string> kReleaseFields = {
    "release_id", "plugin_type", "plugin_id", "version", "publisher_id",
    "signing_key_id", "abi_version", "falcon_version_range", "platforms",
    "dependencies", "permissions", "license", "artifact", "channel",
    "release_notes",
};
const std::set<std::string> kSupportedPlatforms = {
    "windows-x86_64", "windows-arm64", "linux-x86_64", "linux-arm64",
    "macos-x86_64", "macos-arm64",
};
const std::set<std::string> kSupportedTypes = {
    "drive", "protocol", "resource_browser", "ui",
};

bool validate_catalog_doc(const Json& doc, std::string& error) {
    if (!doc.is_object()) { error = "bad_root"; return false; }
    if (!check_required(doc, {"schema_version", "catalog_id", "channel", "publisher",
                              "critical_fields", "revocations", "releases", "updated_at"})) {
        error = "missing_catalog_fields";
        return false;
    }
    if (!doc["schema_version"].is_number_integer() ||
        doc["schema_version"].get<std::int64_t>() != 2) {
        error = "unsupported_schema_version";
        return false;
    }
    std::vector<std::string> critical;
    if (!string_array(doc, "critical_fields", critical)) {
        error = "bad_critical_fields";
        return false;
    }
    std::set<std::string> critical_set(critical.begin(), critical.end());
    for (const auto& field : kMinBaseFields) {
        if (critical_set.count(field) == 0u) {
            error = "missing_critical_field_declaration";
            return false;
        }
    }
    for (auto it = doc.begin(); it != doc.end(); ++it) {
        if (kKnownBaseFields.count(it.key()) == 0u && critical_set.count(it.key()) != 0u) {
            error = "unknown_critical_field";
            return false;
        }
    }
    std::string catalog_id, channel, updated_at, signature;
    if (!field_string(doc, "catalog_id", catalog_id) || !valid_id(catalog_id) ||
        !field_string(doc, "channel", channel) ||
        (channel != "stable" && channel != "beta" && channel != "nightly") ||
        !field_string(doc, "updated_at", updated_at) ||
        !field_string(doc, "signature", signature) || !is_hex(signature, 128u)) {
        error = "bad_catalog_metadata";
        return false;
    }
    const auto& publisher = doc["publisher"];
    if (!publisher.is_object() ||
        !check_required(publisher, {"id", "key_id", "public_key"})) {
        error = "bad_publisher";
        return false;
    }
    std::string pub_id, pub_key, pub_key_id;
    if (!field_string(publisher, "id", pub_id) || !valid_id(pub_id) ||
        !field_string(publisher, "key_id", pub_key_id) || !valid_key_id(pub_key_id) ||
        !field_string(publisher, "public_key", pub_key) || !is_hex(pub_key, 64u)) {
        error = "bad_publisher_identity";
        return false;
    }
    if (!doc["revocations"].is_array() || !doc["releases"].is_array()) {
        error = "bad_revocations_or_releases";
        return false;
    }
    std::set<std::string> release_ids;
    std::set<std::pair<std::string, std::string>> plugin_versions;
    for (const auto& rel : doc["releases"]) {
        if (!rel.is_object()) { error = "bad_release_entry"; return false; }
        for (const auto& field : kReleaseFields) {
            if (rel.find(field) == rel.end()) {
                error = "missing_release_field";
                return false;
            }
        }
        for (auto it = rel.begin(); it != rel.end(); ++it) {
            if (kReleaseFields.count(it.key()) == 0u && critical_set.count(it.key()) != 0u) {
                error = "unknown_release_critical_field";
                return false;
            }
        }
        std::string rid, ptype, pid, version, license, range_text;
        std::uint64_t abi = 0u;
        std::vector<std::string> platforms;
        if (!field_string(rel, "release_id", rid) || !valid_id(rid) ||
            !field_string(rel, "plugin_type", ptype) || kSupportedTypes.count(ptype) == 0u ||
            !field_string(rel, "plugin_id", pid) || !valid_id(pid) ||
            !field_string(rel, "version", version) ||
            !field_string(rel, "license", license) || license.empty() ||
            !field_string(rel, "falcon_version_range", range_text) ||
            !field_uint(rel, "abi_version", abi) ||
            !string_array(rel, "platforms", platforms) || platforms.empty()) {
            error = "bad_release_metadata";
            return false;
        }
        std::array<std::uint64_t, 3> ignored{};
        if (!valid_semver(version, ignored) || !valid_version_constraint(range_text)) {
            error = "bad_release_version";
            return false;
        }
        if (!release_ids.insert(rid).second ||
            !plugin_versions.insert(std::make_pair(pid, version)).second) {
            error = "duplicate_release";
            return false;
        }
        const auto& artifact = rel["artifact"];
        if (!artifact.is_object() ||
            !check_required(artifact, {"url", "length", "sha256"})) {
            error = "bad_artifact";
            return false;
        }
        std::string sha;
        std::uint64_t length = 0u;
        if (!field_string(artifact, "sha256", sha) || !is_hex(sha, 64u) ||
            !field_uint(artifact, "length", length) || length == 0u) {
            error = "bad_artifact";
            return false;
        }
    }
    error.clear();
    return true;
}

CatalogReleaseView make_release_view(const Json& rel,
                                     const std::string& catalog_id,
                                     const std::string& platform,
                                     const std::string& falcon_version,
                                     std::uint32_t abi_version,
                                     const std::set<std::string>& revocations) {
    CatalogReleaseView view;
    field_string(rel, "release_id", view.release_id);
    field_string(rel, "plugin_id", view.plugin_id);
    field_string(rel, "plugin_type", view.plugin_type);
    field_string(rel, "version", view.version);
    field_string(rel, "publisher_id", view.publisher_id);
    field_string(rel, "signing_key_id", view.signing_key_id);
    field_string(rel, "falcon_version_range", view.falcon_version_range);
    field_string(rel, "license", view.license);
    field_string(rel, "channel", view.channel);
    field_string(rel, "release_notes", view.release_notes);
    view.catalog_id = catalog_id;
    std::uint64_t abi = 0u;
    field_uint(rel, "abi_version", abi);
    view.abi_version = static_cast<std::uint32_t>(abi);
    string_array(rel, "platforms", view.platforms);
    string_array(rel, "dependencies", view.dependencies);
    string_array(rel, "permissions", view.permissions);
    const auto& artifact = rel["artifact"];
    field_string(artifact, "url", view.artifact_url);
    field_string(artifact, "sha256", view.artifact_sha256);
    std::uint64_t length = 0u;
    field_uint(artifact, "length", length);
    view.artifact_length = length;
    view.restart_required = (view.plugin_type != "ui");

    if (revocations.count(view.release_id) != 0u) {
        view.compatibility_reason = "revoked_release";
    } else if (std::find(view.platforms.begin(), view.platforms.end(), platform) ==
               view.platforms.end()) {
        view.compatibility_reason = "platform_mismatch";
    } else if (view.abi_version != abi_version) {
        view.compatibility_reason = "abi_mismatch";
    } else if (!version_satisfies(falcon_version, view.falcon_version_range)) {
        view.compatibility_reason = "falcon_version_mismatch";
    } else {
        view.compatible = true;
        view.compatibility_reason = "compatible";
    }
    return view;
}

} // namespace

std::string catalog_browse_status_name(CatalogBrowseResult::Status status) {
    switch (status) {
        case CatalogBrowseResult::Status::Ok: return "ok";
        case CatalogBrowseResult::Status::FetchFailed: return "fetch_failed";
        case CatalogBrowseResult::Status::InvalidDocument: return "invalid_document";
        case CatalogBrowseResult::Status::InvalidSignature: return "invalid_signature";
        case CatalogBrowseResult::Status::Expired: return "expired";
        case CatalogBrowseResult::Status::ClockAnomaly: return "clock_anomaly";
        case CatalogBrowseResult::Status::UntrustedPublisher: return "untrusted_publisher";
        case CatalogBrowseResult::Status::RevokedKey: return "revoked_key";
    }
    return "unknown";
}

std::string current_catalog_platform() {
#if defined(_WIN32) || defined(_WIN64)
#  if defined(_M_ARM64)
    return "windows-arm64";
#  else
    return "windows-x86_64";
#  endif
#elif defined(__APPLE__)
#  if defined(__aarch64__) || defined(__arm64__)
    return "macos-arm64";
#  else
    return "macos-x86_64";
#  endif
#else
#  if defined(__aarch64__) || defined(__arm64__)
    return "linux-arm64";
#  else
    return "linux-x86_64";
#  endif
#endif
}

bool catalog_verify_ed25519(const std::string& canonical_payload,
                            const std::string& public_key_hex,
                            const std::string& signature_hex) {
    if (canonical_payload.empty() || !is_hex(public_key_hex, 64u) ||
        !is_hex(signature_hex, 128u)) return false;
    std::string pub;
    std::string sig;
    if (!unhex(public_key_hex, pub) || !unhex(signature_hex, sig)) return false;
    EVP_PKEY* pkey = EVP_PKEY_new_raw_public_key(
        EVP_PKEY_ED25519, nullptr,
        reinterpret_cast<const unsigned char*>(pub.data()), pub.size());
    if (pkey == nullptr) return false;
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        EVP_PKEY_free(pkey);
        return false;
    }
    const bool ok = EVP_DigestVerifyInit(ctx, nullptr, nullptr, nullptr, pkey) == 1 &&
                    EVP_DigestVerify(ctx,
                                     reinterpret_cast<const unsigned char*>(sig.data()),
                                     sig.size(),
                                     reinterpret_cast<const unsigned char*>(canonical_payload.data()),
                                     canonical_payload.size()) == 1;
    EVP_MD_CTX_free(ctx);
    EVP_PKEY_free(pkey);
    return ok;
}

bool catalog_canonical_json(const std::string& json_text,
                            std::string& canonical_out,
                            std::string& error) {
    Json doc = Json::parse(json_text, nullptr, false);
    if (doc.is_discarded()) {
        error = "invalid_json";
        return false;
    }
    if (!canonicalize_value(doc)) {
        error = "non_canonical_number";
        return false;
    }
    canonical_out = doc.dump(-1, ' ', false, Json::error_handler_t::strict);
    error.clear();
    return true;
}

RemoteCatalogBrowser::RemoteCatalogBrowser(std::string trust_store_path,
                                           FetchFn fetch,
                                           std::string now_iso)
    : trust_store_path_(std::move(trust_store_path)),
      fetch_(std::move(fetch)),
      now_iso_(std::move(now_iso)) {}

bool RemoteCatalogBrowser::load(std::string& error) {
    roots_.clear();
    std::ifstream in(trust_store_path_);
    if (!in.is_open()) {
        // Missing store means zero trust roots, not an error.
        error.clear();
        return true;
    }
    std::ostringstream buffer;
    buffer << in.rdbuf();
    Json doc = Json::parse(buffer.str(), nullptr, false);
    if (doc.is_discarded() || !doc.is_object() ||
        !check_required(doc, {"schema_version", "roots"}) ||
        !doc["schema_version"].is_number_integer() ||
        doc["schema_version"].get<std::int64_t>() != 1 ||
        !doc["roots"].is_array()) {
        error = "invalid_trust_store";
        return false;
    }
    for (const auto& item : doc["roots"]) {
        if (!item.is_object() ||
            !check_required(item, {"root_id", "root_public_key", "source", "added_at",
                                   "root_json"})) {
            error = "invalid_trust_store_entry";
            roots_.clear();
            return false;
        }
        TrustRootDoc parsed;
        std::string parse_error;
        std::string root_json;
        std::string source;
        std::string added_at;
        if (!field_string(item, "root_json", root_json) ||
            !field_string(item, "source", source) ||
            !field_string(item, "added_at", added_at)) {
            error = "invalid_trust_store_entry";
            roots_.clear();
            return false;
        }
        if (!parse_trust_root(root_json, parsed, parse_error)) {
            error = "invalid_trust_store_root:" + parse_error;
            roots_.clear();
            return false;
        }
        CatalogTrustRoot root;
        root.root_id = parsed.root_id;
        root.root_public_key = parsed.root_public_key;
        root.source = source;
        root.added_at = added_at;
        root.root_json = root_json;
        if (root.source != "official" && root.source != "custom") {
            error = "invalid_trust_store_source";
            roots_.clear();
            return false;
        }
        roots_.push_back(std::move(root));
    }
    error.clear();
    return true;
}

bool RemoteCatalogBrowser::save(std::string& error) const {
    Json doc;
    doc["schema_version"] = 1;
    doc["roots"] = Json::array();
    for (const auto& root : roots_) {
        Json entry;
        entry["root_id"] = root.root_id;
        entry["root_public_key"] = root.root_public_key;
        entry["source"] = root.source;
        entry["added_at"] = root.added_at;
        entry["root_json"] = root.root_json;
        doc["roots"].push_back(std::move(entry));
    }
    std::ofstream out(trust_store_path_, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) {
        error = "trust_store_write_failed";
        return false;
    }
    out << doc.dump(2);
    if (!out.good()) {
        error = "trust_store_write_failed";
        return false;
    }
    error.clear();
    return true;
}

bool RemoteCatalogBrowser::add_trust_root(const std::string& root_json,
                                          const std::string& source,
                                          std::string& error) {
    TrustRootDoc parsed;
    if (!parse_trust_root(root_json, parsed, error)) return false;
    if (source != "official" && source != "custom") {
        error = "bad_trust_root_source";
        return false;
    }
    for (const auto& existing : roots_) {
        if (existing.root_id == parsed.root_id ||
            existing.root_public_key == parsed.root_public_key) {
            error = "duplicate_trust_root";
            return false;
        }
    }
    std::int64_t now = 0;
    if (!parse_iso_epoch(now_iso_, now)) {
        error = "bad_clock";
        return false;
    }
    CatalogTrustRoot root;
    root.root_id = parsed.root_id;
    root.root_public_key = parsed.root_public_key;
    root.source = source;
    root.added_at = now_iso_;
    root.root_json = root_json;
    roots_.push_back(std::move(root));
    if (!save(error)) {
        roots_.pop_back();
        return false;
    }
    error.clear();
    return true;
}

bool RemoteCatalogBrowser::remove_trust_root(const std::string& root_id,
                                             std::string& error) {
    const auto before = roots_.size();
    roots_.erase(std::remove_if(roots_.begin(), roots_.end(),
                                [&root_id](const CatalogTrustRoot& r) {
                                    return r.root_id == root_id;
                                }),
                 roots_.end());
    if (roots_.size() == before) {
        error = "unknown_trust_root";
        return false;
    }
    if (!save(error)) {
        error = "trust_store_write_failed";
        return false;
    }
    error.clear();
    return true;
}

CatalogBrowseResult RemoteCatalogBrowser::browse(const std::string& catalog_url,
                                                 const std::string& platform,
                                                 const std::string& falcon_version,
                                                 std::uint32_t abi_version) {
    std::int64_t now = 0;
    if (!parse_iso_epoch(now_iso_, now)) {
        return reject(CatalogBrowseResult::Status::ClockAnomaly,
                      "bad_clock", "invalid evaluation clock");
    }
    if (roots_.empty()) {
        return reject(CatalogBrowseResult::Status::UntrustedPublisher,
                      "no_trust_root", "no catalog trust root configured");
    }
    std::string body;
    std::string fetch_error;
    if (!fetch_ || !fetch_(catalog_url, body, fetch_error)) {
        return reject(CatalogBrowseResult::Status::FetchFailed,
                      "catalog_fetch_failed",
                      fetch_error.empty() ? "catalog fetch failed" : fetch_error);
    }
    Json doc = Json::parse(body, nullptr, false);
    std::string error;
    if (!validate_catalog_doc(doc, error)) {
        return reject(CatalogBrowseResult::Status::InvalidDocument,
                      error, "catalog schema rejected");
    }
    std::string signature;
    field_string(doc, "signature", signature);
    Json unsigned_doc = doc;
    unsigned_doc.erase("signature");
    if (!canonicalize_value(unsigned_doc)) {
        return reject(CatalogBrowseResult::Status::InvalidDocument,
                      "non_canonical_number", "catalog is not canonical JSON");
    }
    const std::string canonical = unsigned_doc.dump(-1, ' ', false,
                                                    Json::error_handler_t::strict);
    std::string pub_id, key_id, pub_key, catalog_id, updated_at;
    field_string(doc["publisher"], "id", pub_id);
    field_string(doc["publisher"], "key_id", key_id);
    field_string(doc["publisher"], "public_key", pub_key);
    field_string(doc, "catalog_id", catalog_id);
    field_string(doc, "updated_at", updated_at);
    if (!catalog_verify_ed25519(canonical, pub_key, signature)) {
        return reject(CatalogBrowseResult::Status::InvalidSignature,
                      "bad_catalog_signature", "catalog signature verification failed");
    }
    std::int64_t updated = 0;
    if (!parse_iso_epoch(updated_at, updated)) {
        return reject(CatalogBrowseResult::Status::InvalidDocument,
                      "bad_catalog_timestamp", "invalid catalog timestamp");
    }
    const std::int64_t skew = kClockSkewDays * kSecondsPerDay;
    if (updated > now + skew) {
        return reject(CatalogBrowseResult::Status::ClockAnomaly,
                      "catalog_future_timestamp", "catalog timestamp is ahead of clock");
    }
    if (now - updated > kMaxCatalogAgeDays * kSecondsPerDay) {
        return reject(CatalogBrowseResult::Status::Expired,
                      "catalog_expired", "catalog exceeds freshness window");
    }
    std::string denial_code;
    std::string denial_status;
    bool authorized = false;
    for (const auto& root : roots_) {
        TrustRootDoc root_doc;
        std::string parse_error;
        if (!parse_trust_root(root.root_json, root_doc, parse_error)) continue;
        std::int64_t min_bound = std::numeric_limits<std::int64_t>::max();
        std::int64_t max_bound = std::numeric_limits<std::int64_t>::min();
        for (const auto& key : root_doc.keys) {
            min_bound = std::min(min_bound, key.not_before);
            max_bound = std::max(max_bound, key.not_after);
        }
        const std::int64_t skew = kClockSkewDays * kSecondsPerDay;
        if (now < min_bound - skew || now > max_bound + skew) {
            denial_status = "clock_anomaly";
            denial_code = "clock_anomaly";
            continue;
        }
        std::string reason;
        if (authorized_by_root(root_doc, pub_id, key_id, pub_key, catalog_id, now, reason)) {
            authorized = true;
            break;
        }
        if (reason == "revoked_key" || reason == "expired_key" || reason == "not_yet_valid") {
            denial_status = "revoked_key";
            denial_code = reason;
        } else if (denial_status.empty() || denial_status == "untrusted_publisher") {
            denial_status = "untrusted_publisher";
            denial_code = reason;
        }
    }
    if (!authorized) {
        const auto status = denial_status.empty()
                                ? CatalogBrowseResult::Status::UntrustedPublisher
                                : (denial_status == "revoked_key"
                                       ? CatalogBrowseResult::Status::RevokedKey
                                       : (denial_status == "clock_anomaly"
                                              ? CatalogBrowseResult::Status::ClockAnomaly
                                              : CatalogBrowseResult::Status::UntrustedPublisher));
        return reject(status, denial_code.empty() ? "untrusted_publisher" : denial_code,
                      "publisher/key not authorized by any trust root");
    }

    std::set<std::string> revocations;
    for (const auto& item : doc["revocations"]) {
        if (item.is_string()) revocations.insert(item.get<std::string>());
    }
    CatalogBrowseResult result;
    result.status = CatalogBrowseResult::Status::Ok;
    result.reason_code = "ok";
    result.message = "catalog verified";
    result.catalog_id = catalog_id;
    result.publisher_id = pub_id;
    std::array<std::uint64_t, 3> parsed_version{};
    const bool valid_falcon_version = valid_semver(falcon_version, parsed_version);
    for (const auto& rel : doc["releases"]) {
        result.releases.push_back(make_release_view(
            rel, catalog_id, platform,
            valid_falcon_version ? falcon_version : std::string(),
            abi_version, revocations));
    }
    return result;
}

} // namespace falcon::drives
