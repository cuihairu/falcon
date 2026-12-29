/**
 * @file sdk_contract_suite.cpp
 * @brief MOB-017 cross-platform SDK contract cases and honest result matrix
 */

#include "falcon/sdk_contract_suite.hpp"

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace falcon {
namespace {

struct PlatformInfo {
    ContractPlatform platform;
    const char* name;
};

constexpr PlatformInfo kPlatforms[] = {
    {ContractPlatform::DesktopWindows, "desktop_windows"},
    {ContractPlatform::Android, "android"},
    {ContractPlatform::Ios, "ios"},
    {ContractPlatform::HarmonyOs, "harmonyos"},
};

struct StatusInfo {
    ContractStatus status;
    const char* name;
};

constexpr StatusInfo kStatuses[] = {
    {ContractStatus::Pass, "pass"},
    {ContractStatus::Unsupported, "unsupported"},
    {ContractStatus::Untested, "untested"},
    {ContractStatus::Failed, "failed"},
};

const std::string kEvidencePrefixes[] = {"device:", "simulator:", "ci:"};

bool valid_platform_name(const std::string& name) {
    for (const auto& item : kPlatforms) {
        if (name == item.name) return true;
    }
    return false;
}

bool valid_status_name(const std::string& name) {
    for (const auto& item : kStatuses) {
        if (name == item.name) return true;
    }
    return false;
}

/// Passing requires a concrete, attributable execution source; bare assertions
/// such as "pass"/"assuming parity" are rejected.
bool has_real_evidence(const std::string& evidence) {
    for (const auto& prefix : kEvidencePrefixes) {
        if (evidence.compare(0, prefix.size(), prefix) != 0) continue;
        const std::string tail = evidence.substr(prefix.size());
        if (tail.size() < 4u) return false;
        bool has_digit = false;
        bool has_alpha = false;
        for (char c : tail) {
            const unsigned char uc = static_cast<unsigned char>(c);
            if (std::isalnum(uc) != 0) {
                if (std::isdigit(uc) != 0) has_digit = true;
                else has_alpha = true;
            } else if (c != '-' && c != '_' && c != '.' && c != '/') {
                return false;
            }
        }
        return has_alpha && has_digit;
    }
    return false;
}

// ---------------------------------------------------------------------------
// Minimal strict JSON parser for validating exported contract matrices.
// Avoids a hard dependency on nlohmann_json in falcon_core while still
// rejecting malformed documents, duplicate keys and trailing garbage.
// ---------------------------------------------------------------------------

struct JsonValue {
    enum class Type { Null, Bool, Number, String, Array, Object };

    Type type = Type::Null;
    bool boolean = false;
    std::string number;
    std::string string;
    std::vector<JsonValue> array;
    std::map<std::string, JsonValue> object;
};

class JsonParser {
public:
    explicit JsonParser(const std::string& text) : text_(text) {}

    bool parse(JsonValue& out, std::string& error) {
        skip_ws();
        if (!parse_value(out, error)) return false;
        skip_ws();
        if (pos_ != text_.size()) {
            error = "trailing_characters";
            return false;
        }
        return true;
    }

private:
    void skip_ws() {
        while (pos_ < text_.size()) {
            const char c = text_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') ++pos_;
            else break;
        }
    }

    static void append_utf8(std::string& out, std::uint32_t cp) {
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool hex4(std::uint32_t& out) {
        if (pos_ + 4u > text_.size()) return false;
        out = 0u;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out |= static_cast<std::uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out |= static_cast<std::uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out |= static_cast<std::uint32_t>(c - 'A' + 10);
            else return false;
        }
        return true;
    }

    bool parse_string(std::string& out) {
        if (pos_ >= text_.size() || text_[pos_] != '"') return false;
        ++pos_;
        out.clear();
        while (pos_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[pos_++]);
            if (c == '"') return true;
            if (c < 0x20u) return false;
            if (c != '\\') {
                out.push_back(static_cast<char>(c));
                continue;
            }
            if (pos_ >= text_.size()) return false;
            const char esc = text_[pos_++];
            switch (esc) {
                case '"': out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/': out.push_back('/'); break;
                case 'b': out.push_back('\b'); break;
                case 'f': out.push_back('\f'); break;
                case 'n': out.push_back('\n'); break;
                case 'r': out.push_back('\r'); break;
                case 't': out.push_back('\t'); break;
                case 'u': {
                    std::uint32_t cp = 0u;
                    if (!hex4(cp)) return false;
                    if (cp >= 0xD800u && cp <= 0xDBFFu) {
                        if (pos_ + 2u > text_.size() || text_[pos_] != '\\' ||
                            text_[pos_ + 1] != 'u') return false;
                        pos_ += 2u;
                        std::uint32_t low = 0u;
                        if (!hex4(low) || low < 0xDC00u || low > 0xDFFFu) return false;
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (low - 0xDC00u);
                    } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                        return false;
                    }
                    append_utf8(out, cp);
                    break;
                }
                default: return false;
            }
        }
        return false;
    }

    bool parse_number(std::string& out) {
        const std::size_t start = pos_;
        if (pos_ < text_.size() && text_[pos_] == '-') ++pos_;
        if (pos_ >= text_.size()) return false;
        if (text_[pos_] == '0') {
            ++pos_;
        } else if (text_[pos_] >= '1' && text_[pos_] <= '9') {
            while (pos_ < text_.size() &&
                   text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        } else {
            return false;
        }
        if (pos_ < text_.size() && text_[pos_] == '.') {
            ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') return false;
            while (pos_ < text_.size() &&
                   text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        }
        if (pos_ < text_.size() && (text_[pos_] == 'e' || text_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < text_.size() && (text_[pos_] == '+' || text_[pos_] == '-')) ++pos_;
            if (pos_ >= text_.size() || text_[pos_] < '0' || text_[pos_] > '9') return false;
            while (pos_ < text_.size() &&
                   text_[pos_] >= '0' && text_[pos_] <= '9') ++pos_;
        }
        out = text_.substr(start, pos_ - start);
        return true;
    }

    bool parse_value(JsonValue& out, std::string& error) {
        skip_ws();
        if (pos_ >= text_.size()) {
            error = "unexpected_end";
            return false;
        }
        const char c = text_[pos_];
        if (c == '"') {
            out.type = JsonValue::Type::String;
            if (!parse_string(out.string)) {
                error = "invalid_string";
                return false;
            }
            return true;
        }
        if (c == '{') {
            ++pos_;
            out.type = JsonValue::Type::Object;
            skip_ws();
            if (pos_ < text_.size() && text_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (true) {
                skip_ws();
                if (pos_ >= text_.size()) {
                    error = "unexpected_end";
                    return false;
                }
                std::string key;
                if (!parse_string(key)) {
                    error = "invalid_object_key";
                    return false;
                }
                if (out.object.count(key) != 0u) {
                    error = "duplicate_object_key";
                    return false;
                }
                skip_ws();
                if (pos_ >= text_.size() || text_[pos_] != ':') {
                    error = "missing_colon";
                    return false;
                }
                ++pos_;
                JsonValue child;
                if (!parse_value(child, error)) return false;
                out.object.emplace(std::move(key), std::move(child));
                skip_ws();
                if (pos_ < text_.size() && text_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < text_.size() && text_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                error = "invalid_object";
                return false;
            }
        }
        if (c == '[') {
            ++pos_;
            out.type = JsonValue::Type::Array;
            skip_ws();
            if (pos_ < text_.size() && text_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (true) {
                JsonValue child;
                if (!parse_value(child, error)) return false;
                out.array.push_back(std::move(child));
                skip_ws();
                if (pos_ < text_.size() && text_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (pos_ < text_.size() && text_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                error = "invalid_array";
                return false;
            }
        }
        if (c == 't' && text_.compare(pos_, 4u, "true") == 0) {
            pos_ += 4u;
            out.type = JsonValue::Type::Bool;
            out.boolean = true;
            return true;
        }
        if (c == 'f' && text_.compare(pos_, 5u, "false") == 0) {
            pos_ += 5u;
            out.type = JsonValue::Type::Bool;
            out.boolean = false;
            return true;
        }
        if (c == 'n' && text_.compare(pos_, 4u, "null") == 0) {
            pos_ += 4u;
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            out.type = JsonValue::Type::Number;
            if (!parse_number(out.number)) {
                error = "invalid_number";
                return false;
            }
            return true;
        }
        error = "unexpected_token";
        return false;
    }

    const std::string& text_;
    std::size_t pos_ = 0u;
};

std::string json_escape(const std::string& input) {
    std::string out;
    out.reserve(input.size() + 2u);
    for (unsigned char c : input) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20u) {
                    static constexpr char kHex[] = "0123456789abcdef";
                    out += "\\u00";
                    out.push_back(kHex[(c >> 4) & 0xFu]);
                    out.push_back(kHex[c & 0xFu]);
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

const JsonValue* find_member(const JsonValue& obj, const std::string& key) {
    auto it = obj.object.find(key);
    return it == obj.object.end() ? nullptr : &it->second;
}

bool check_allowed_keys(const JsonValue& obj,
                        const std::set<std::string>& allowed,
                        const std::set<std::string>& required,
                        std::string& error) {
    for (const auto& kv : obj.object) {
        if (allowed.count(kv.first) == 0u) {
            error = "unknown_field:" + kv.first;
            return false;
        }
    }
    for (const auto& key : required) {
        if (obj.object.count(key) == 0u) {
            error = "missing_field:" + key;
            return false;
        }
    }
    return true;
}

} // namespace

std::string contract_status_name(ContractStatus status) {
    for (const auto& item : kStatuses) {
        if (item.status == status) return item.name;
    }
    return "unknown";
}

std::string contract_platform_name(ContractPlatform platform) {
    for (const auto& item : kPlatforms) {
        if (item.platform == platform) return item.name;
    }
    return "unknown";
}

const std::vector<ContractCase>& sdk_contract_cases() {
    static const std::vector<ContractCase> cases = {
        {"MOB017.CREATE_WITHOUT_START",
         "Create a transfer task without starting transfer immediately",
         "task.create_deferred"},
        {"MOB017.CANCEL_BEFORE_START",
         "Cancel a created but not yet started task with no side effects",
         "task.cancel_deferred"},
        {"MOB017.CHECKPOINT_RESUME",
         "Resume from persisted checkpoint after process restart",
         "task.checkpoint_resume"},
        {"MOB017.STALE_EVENTS",
         "Ignore events carrying stale generation or session identifiers",
         "events.generation_filter"},
        {"MOB017.AUTH_EXPIRED",
         "Fail closed when authorization expires mid-transfer",
         "auth.expiry_check"},
        {"MOB017.CALLBACK_DESTROYED",
         "Tear down safely after callback consumer destruction",
         "callbacks.lifetime_guard"},
        {"MOB017.RESOURCE_RELEASE",
         "Release file handles, sockets and temporary files on finish and cancel",
         "resources.deterministic_release"},
    };
    return cases;
}

bool SdkContractMatrix::record(const ContractResult& result, std::string& error) {
    bool known_case = false;
    for (const auto& item : sdk_contract_cases()) {
        if (item.id == result.case_id) {
            known_case = true;
            break;
        }
    }
    if (!known_case) {
        error = "unknown_case:" + result.case_id;
        return false;
    }
    if (!valid_platform_name(contract_platform_name(result.platform))) {
        error = "unknown_platform";
        return false;
    }
    if (!valid_status_name(contract_status_name(result.status))) {
        error = "unknown_status";
        return false;
    }
    for (const auto& existing : results_) {
        if (existing.platform == result.platform && existing.case_id == result.case_id) {
            error = "duplicate_result:" + contract_platform_name(result.platform) +
                    ":" + result.case_id;
            return false;
        }
    }
    if (result.status == ContractStatus::Pass) {
        if (!has_real_evidence(result.evidence)) {
            error = "pass_requires_real_evidence:" + result.case_id;
            return false;
        }
    } else if (result.status == ContractStatus::Unsupported ||
               result.status == ContractStatus::Failed) {
        if (result.reason_code.empty()) {
            error = "reason_code_required:" + result.case_id;
            return false;
        }
        if (!result.evidence.empty()) {
            error = "non_pass_must_not_report_evidence:" + result.case_id;
            return false;
        }
    } else {
        if (!result.reason_code.empty() || !result.evidence.empty()) {
            error = "untested_must_not_report_outcome:" + result.case_id;
            return false;
        }
    }
    results_.push_back(result);
    error.clear();
    return true;
}

std::string SdkContractMatrix::export_json() const {
    std::string out = "{\n  \"schema_version\": 1,\n  \"cases\": [";
    const auto& cases = sdk_contract_cases();
    for (std::size_t i = 0; i < cases.size(); ++i) {
        if (i != 0u) out += ',';
        out += "\n    {\"id\": \"" + json_escape(cases[i].id) +
               "\", \"title\": \"" + json_escape(cases[i].title) +
               "\", \"required_capability\": \"" +
               json_escape(cases[i].required_capability) + "\"}";
    }
    out += "\n  ],\n  \"results\": [";
    for (std::size_t i = 0; i < results_.size(); ++i) {
        const auto& r = results_[i];
        if (i != 0u) out += ',';
        out += "\n    {\"platform\": \"" + json_escape(contract_platform_name(r.platform)) +
               "\", \"case_id\": \"" + json_escape(r.case_id) +
               "\", \"status\": \"" + json_escape(contract_status_name(r.status)) +
               "\", \"reason_code\": \"" + json_escape(r.reason_code) +
               "\", \"evidence\": \"" + json_escape(r.evidence) + "\"}";
    }
    out += "\n  ]\n}\n";
    return out;
}

std::size_t SdkContractMatrix::pass_count(ContractPlatform platform) const {
    return static_cast<std::size_t>(
        std::count_if(results_.begin(), results_.end(),
                      [platform](const ContractResult& r) {
                          return r.platform == platform &&
                                 r.status == ContractStatus::Pass;
                      }));
}

std::size_t SdkContractMatrix::untested_count(ContractPlatform platform) const {
    std::set<std::string> decided;
    for (const auto& r : results_) {
        if (r.platform == platform) decided.insert(r.case_id);
    }
    std::size_t count = 0u;
    for (const auto& item : sdk_contract_cases()) {
        if (decided.count(item.id) == 0u) ++count;
    }
    return count;
}

bool validate_sdk_contract_json(const std::string& json_text,
                                std::string& error) {
    JsonValue root;
    JsonParser parser(json_text);
    if (!parser.parse(root, error)) return false;
    if (root.type != JsonValue::Type::Object) {
        error = "root_must_be_object";
        return false;
    }
    if (!check_allowed_keys(root, {"schema_version", "cases", "results"},
                            {"schema_version", "cases", "results"}, error)) {
        return false;
    }
    const JsonValue* version = find_member(root, "schema_version");
    if (version->type != JsonValue::Type::Number || version->number != "1") {
        error = "unsupported_schema_version";
        return false;
    }
    const JsonValue* cases = find_member(root, "cases");
    if (cases->type != JsonValue::Type::Array ||
        cases->array.size() != sdk_contract_cases().size()) {
        error = "invalid_cases";
        return false;
    }
    std::set<std::string> case_ids;
    for (const auto& item : sdk_contract_cases()) case_ids.insert(item.id);
    std::set<std::string> seen_cases;
    for (const auto& item : cases->array) {
        if (item.type != JsonValue::Type::Object) {
            error = "invalid_case_definition";
            return false;
        }
        if (item.object.size() != 3u ||
            !check_allowed_keys(item, {"id", "title", "required_capability"},
                                {"id", "title", "required_capability"}, error)) {
            return false;
        }
        const JsonValue* id = find_member(item, "id");
        const JsonValue* title = find_member(item, "title");
        const JsonValue* cap = find_member(item, "required_capability");
        if (id->type != JsonValue::Type::String || title->type != JsonValue::Type::String ||
            cap->type != JsonValue::Type::String || case_ids.count(id->string) == 0u) {
            error = "unknown_case_definition";
            return false;
        }
        if (!seen_cases.insert(id->string).second) {
            error = "duplicate_case_definition";
            return false;
        }
    }
    if (seen_cases != case_ids) {
        error = "incomplete_case_definitions";
        return false;
    }
    const JsonValue* results = find_member(root, "results");
    if (results->type != JsonValue::Type::Array) {
        error = "invalid_results";
        return false;
    }
    std::set<std::pair<std::string, std::string>> seen_results;
    for (const auto& item : results->array) {
        if (item.type != JsonValue::Type::Object) {
            error = "result_must_be_object";
            return false;
        }
        if (!check_allowed_keys(item, {"platform", "case_id", "status",
                                       "reason_code", "evidence"},
                                {"platform", "case_id", "status"}, error)) {
            return false;
        }
        const JsonValue* platform = find_member(item, "platform");
        const JsonValue* case_id = find_member(item, "case_id");
        const JsonValue* status = find_member(item, "status");
        const JsonValue* reason = find_member(item, "reason_code");
        const JsonValue* evidence = find_member(item, "evidence");
        if (platform->type != JsonValue::Type::String ||
            !valid_platform_name(platform->string)) {
            error = "unknown_platform";
            return false;
        }
        if (case_id->type != JsonValue::Type::String ||
            case_ids.count(case_id->string) == 0u) {
            error = "unknown_case";
            return false;
        }
        if (status->type != JsonValue::Type::String ||
            !valid_status_name(status->string)) {
            error = "unknown_status";
            return false;
        }
        if ((reason != nullptr && reason->type != JsonValue::Type::String) ||
            (evidence != nullptr && evidence->type != JsonValue::Type::String)) {
            error = "invalid_field_type";
            return false;
        }
        const std::string reason_text =
            (reason == nullptr) ? std::string() : reason->string;
        const std::string evidence_text =
            (evidence == nullptr) ? std::string() : evidence->string;
        if (status->string == "pass" && !has_real_evidence(evidence_text)) {
            error = "pass_requires_real_evidence";
            return false;
        }
        if ((status->string == "unsupported" || status->string == "failed") &&
            reason_text.empty()) {
            error = "reason_code_required";
            return false;
        }
        if (status->string == "untested" &&
            (!reason_text.empty() || !evidence_text.empty())) {
            error = "untested_must_not_report_outcome";
            return false;
        }
        const auto key = std::make_pair(platform->string, case_id->string);
        if (!seen_results.insert(key).second) {
            error = "duplicate_result";
            return false;
        }
    }
    error.clear();
    return true;
}

} // namespace falcon
