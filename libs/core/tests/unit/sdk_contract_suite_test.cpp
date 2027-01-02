/**
 * @file sdk_contract_suite_test.cpp
 * @brief MOB-017 cross-platform SDK contract cases and honest matrix tests
 */

#include <falcon/sdk_contract_suite.hpp>

#include <gtest/gtest.h>

#include <set>
#include <string>

namespace falcon {
namespace {

const char* kFirstCase = "MOB017.CREATE_WITHOUT_START";
const char* kSecondCase = "MOB017.CANCEL_BEFORE_START";
const char* kDesktopEvidence = "ci:falcon_sdk_contract_tests-20261229";

ContractResult result(ContractPlatform platform,
                      const std::string& case_id,
                      ContractStatus status,
                      const std::string& reason_code = {},
                      const std::string& evidence = {}) {
    return ContractResult{platform, case_id, status, reason_code, evidence};
}

TEST(SdkContractSuiteTest, CasesAreCompleteAndBackendNeutral) {
    const auto& cases = sdk_contract_cases();
    ASSERT_EQ(cases.size(), 7u);
    std::set<std::string> ids;
    for (const auto& item : cases) {
        EXPECT_FALSE(item.id.empty());
        EXPECT_FALSE(item.title.empty());
        EXPECT_FALSE(item.required_capability.empty());
        EXPECT_TRUE(ids.insert(item.id).second) << item.id;
    }
    EXPECT_EQ(ids.count("MOB017.CREATE_WITHOUT_START"), 1u);
    EXPECT_EQ(ids.count("MOB017.CANCEL_BEFORE_START"), 1u);
    EXPECT_EQ(ids.count("MOB017.CHECKPOINT_RESUME"), 1u);
    EXPECT_EQ(ids.count("MOB017.STALE_EVENTS"), 1u);
    EXPECT_EQ(ids.count("MOB017.AUTH_EXPIRED"), 1u);
    EXPECT_EQ(ids.count("MOB017.CALLBACK_DESTROYED"), 1u);
    EXPECT_EQ(ids.count("MOB017.RESOURCE_RELEASE"), 1u);
}

TEST(SdkContractSuiteTest, PlatformAndStatusNamesAreStable) {
    EXPECT_EQ(contract_status_name(ContractStatus::Pass), "pass");
    EXPECT_EQ(contract_status_name(ContractStatus::Unsupported), "unsupported");
    EXPECT_EQ(contract_status_name(ContractStatus::Untested), "untested");
    EXPECT_EQ(contract_status_name(ContractStatus::Failed), "failed");
    EXPECT_EQ(contract_platform_name(ContractPlatform::DesktopWindows), "desktop_windows");
    EXPECT_EQ(contract_platform_name(ContractPlatform::Android), "android");
    EXPECT_EQ(contract_platform_name(ContractPlatform::Ios), "ios");
    EXPECT_EQ(contract_platform_name(ContractPlatform::HarmonyOs), "harmonyos");
}

TEST(SdkContractSuiteTest, UntestedByDefaultForEveryPlatform) {
    SdkContractMatrix matrix;
    std::string error;
    EXPECT_EQ(matrix.results().size(), 0u);
    for (auto platform : {ContractPlatform::DesktopWindows, ContractPlatform::Android,
                          ContractPlatform::Ios, ContractPlatform::HarmonyOs}) {
        EXPECT_EQ(matrix.pass_count(platform), 0u);
        EXPECT_EQ(matrix.untested_count(platform), sdk_contract_cases().size());
    }
    EXPECT_TRUE(validate_sdk_contract_json(matrix.export_json(), error)) << error;
}

TEST(SdkContractSuiteTest, PassRequiresAttributableExecutionEvidence) {
    SdkContractMatrix matrix;
    std::string error;
    EXPECT_FALSE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                      ContractStatus::Pass, {}, {}), error));
    EXPECT_EQ(error, "pass_requires_real_evidence:" + std::string(kFirstCase));
    EXPECT_FALSE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                      ContractStatus::Pass, {}, "assumed_ok"), error));
    EXPECT_EQ(error, "pass_requires_real_evidence:" + std::string(kFirstCase));
    EXPECT_FALSE(matrix.record(result(ContractPlatform::Android, kFirstCase,
                                      ContractStatus::Pass, {}, "device:1"), error));
    EXPECT_TRUE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                     ContractStatus::Pass, {}, kDesktopEvidence), error))
        << error;
    EXPECT_EQ(matrix.pass_count(ContractPlatform::DesktopWindows), 1u);
    EXPECT_EQ(matrix.untested_count(ContractPlatform::DesktopWindows),
              sdk_contract_cases().size() - 1u);
    EXPECT_EQ(matrix.pass_count(ContractPlatform::Android), 0u);
    EXPECT_TRUE(validate_sdk_contract_json(matrix.export_json(), error)) << error;
}

TEST(SdkContractSuiteTest, SimulatorAndDeviceEvidenceAreAcceptedPerPlatform) {
    SdkContractMatrix matrix;
    std::string error;
    ASSERT_TRUE(matrix.record(result(ContractPlatform::Android, kFirstCase,
                                     ContractStatus::Pass, {},
                                     "simulator:api34-run17"), error)) << error;
    ASSERT_TRUE(matrix.record(result(ContractPlatform::Ios, kFirstCase,
                                     ContractStatus::Pass, {},
                                     "device:iphone15-run42"), error)) << error;
    EXPECT_EQ(matrix.pass_count(ContractPlatform::Android), 1u);
    EXPECT_EQ(matrix.pass_count(ContractPlatform::Ios), 1u);
    EXPECT_EQ(matrix.pass_count(ContractPlatform::HarmonyOs), 0u);
    EXPECT_TRUE(validate_sdk_contract_json(matrix.export_json(), error)) << error;
}

TEST(SdkContractSuiteTest, UnsupportedAndFailedRequireReasonAndNoEvidence) {
    SdkContractMatrix matrix;
    std::string error;
    EXPECT_FALSE(matrix.record(result(ContractPlatform::HarmonyOs, kSecondCase,
                                      ContractStatus::Unsupported), error));
    EXPECT_EQ(error, "reason_code_required:" + std::string(kSecondCase));
    EXPECT_FALSE(matrix.record(result(ContractPlatform::HarmonyOs, kSecondCase,
                                      ContractStatus::Unsupported, "backend.no_deferred_create",
                                      kDesktopEvidence), error));
    EXPECT_EQ(error, "non_pass_must_not_report_evidence:" + std::string(kSecondCase));
    EXPECT_TRUE(matrix.record(result(ContractPlatform::HarmonyOs, kSecondCase,
                                     ContractStatus::Unsupported,
                                     "backend.no_deferred_create"), error)) << error;
    EXPECT_TRUE(matrix.record(result(ContractPlatform::DesktopWindows, kSecondCase,
                                     ContractStatus::Failed, "adapter.checkpoint_corrupt"),
                              error)) << error;
    EXPECT_EQ(matrix.pass_count(ContractPlatform::HarmonyOs), 0u);
    EXPECT_EQ(matrix.untested_count(ContractPlatform::HarmonyOs),
              sdk_contract_cases().size() - 1u);
    EXPECT_TRUE(validate_sdk_contract_json(matrix.export_json(), error)) << error;
}

TEST(SdkContractSuiteTest, UntestedMustNotCarryOutcome) {
    SdkContractMatrix matrix;
    std::string error;
    EXPECT_FALSE(matrix.record(result(ContractPlatform::Ios, kFirstCase,
                                      ContractStatus::Untested,
                                      "backend.pending"), error));
    EXPECT_EQ(error, "untested_must_not_report_outcome:" + std::string(kFirstCase));
    EXPECT_FALSE(matrix.record(result(ContractPlatform::Ios, kFirstCase,
                                      ContractStatus::Untested, {},
                                      kDesktopEvidence), error));
    EXPECT_EQ(error, "untested_must_not_report_outcome:" + std::string(kFirstCase));
}

TEST(SdkContractSuiteTest, RejectsUnknownCasesAndDuplicateResults) {
    SdkContractMatrix matrix;
    std::string error;
    EXPECT_FALSE(matrix.record(result(ContractPlatform::DesktopWindows, "MOB017.UNKNOWN",
                                      ContractStatus::Untested), error));
    EXPECT_EQ(error, "unknown_case:MOB017.UNKNOWN");
    ASSERT_TRUE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                     ContractStatus::Pass, {}, kDesktopEvidence), error));
    EXPECT_FALSE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                      ContractStatus::Untested), error));
    EXPECT_EQ(error, "duplicate_result:desktop_windows:" + std::string(kFirstCase));
    // Same case on another platform is distinct.
    EXPECT_TRUE(matrix.record(result(ContractPlatform::Android, kFirstCase,
                                     ContractStatus::Untested), error)) << error;
    EXPECT_EQ(matrix.results().size(), 2u);
}

TEST(SdkContractSuiteTest, ExportedJsonRoundTrips) {
    SdkContractMatrix matrix;
    std::string error;
    ASSERT_TRUE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                     ContractStatus::Pass, {}, kDesktopEvidence), error));
    ASSERT_TRUE(matrix.record(result(ContractPlatform::Android, kSecondCase,
                                     ContractStatus::Unsupported,
                                     "backend.no_cancel_before_start"), error));
    ASSERT_TRUE(matrix.record(result(ContractPlatform::Ios, "MOB017.AUTH_EXPIRED",
                                     ContractStatus::Failed, "adapter.auth_not_checked"),
                              error));
    ASSERT_TRUE(matrix.record(result(ContractPlatform::HarmonyOs, "MOB017.CHECKPOINT_RESUME",
                                     ContractStatus::Untested), error));
    const std::string json = matrix.export_json();
    EXPECT_TRUE(validate_sdk_contract_json(json, error)) << error;
    EXPECT_NE(json.find("\"status\": \"pass\""), std::string::npos);
    EXPECT_NE(json.find("\"status\": \"unsupported\""), std::string::npos);
    EXPECT_NE(json.find("\"status\": \"failed\""), std::string::npos);
    EXPECT_NE(json.find("\"status\": \"untested\""), std::string::npos);
}

TEST(SdkContractSuiteTest, ValidationRejectsTamperedDocuments) {
    SdkContractMatrix matrix;
    std::string error;
    ASSERT_TRUE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                     ContractStatus::Pass, {}, kDesktopEvidence), error));
    const std::string valid = matrix.export_json();

    EXPECT_FALSE(validate_sdk_contract_json("{", error));
    EXPECT_EQ(error, "unexpected_end");
    EXPECT_FALSE(validate_sdk_contract_json(valid + " {}", error));
    EXPECT_EQ(error, "trailing_characters");

    auto replaced = [&](const std::string& from, const std::string& to) {
        std::string text = valid;
        const std::size_t at = text.find(from);
        EXPECT_NE(at, std::string::npos) << from;
        if (at == std::string::npos) return std::string();
        text.replace(at, from.size(), to);
        return text;
    };

    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"schema_version\": 1",
                                                     "\"schema_version\": 2"), error));
    EXPECT_EQ(error, "unsupported_schema_version");
    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"status\": \"pass\"",
                                                     "\"status\": \"untested\""), error));
    EXPECT_EQ(error, "untested_must_not_report_outcome");
    EXPECT_FALSE(validate_sdk_contract_json(replaced(kDesktopEvidence, "assumed_pass"), error));
    EXPECT_EQ(error, "pass_requires_real_evidence");
    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"case_id\": \"" + std::string(kFirstCase) + "\"",
                                                     "\"case_id\": \"MOB017.UNKNOWN\""), error));
    EXPECT_EQ(error, "unknown_case");
    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"platform\": \"desktop_windows\"",
                                                     "\"platform\": \"unknown_os\""), error));
    EXPECT_EQ(error, "unknown_platform");
    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"platform\": \"desktop_windows\"",
                                                     "\"platform\": \"desktop_windows\", \"extra\": \"x\""),
                                            error));
    EXPECT_EQ(error, "unknown_field:extra");
    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"reason_code\": \"\"",
                                                     "\"reason_code\": 123"), error));
    EXPECT_EQ(error, "invalid_field_type");
    EXPECT_FALSE(validate_sdk_contract_json(replaced("\"schema_version\": 1",
                                                     "\"schema_version\": 1,\n  \"schema_version\": 1"),
                                            error));
    EXPECT_EQ(error, "duplicate_object_key");
}

TEST(SdkContractSuiteTest, ValidationRejectsDuplicatePlatformCasePairs) {
    std::string error;
    SdkContractMatrix empty;
    std::string duplicated = empty.export_json();
    const std::string results =
        "[\n    {\"platform\": \"android\", \"case_id\": \"MOB017.STALE_EVENTS\", "
        "\"status\": \"untested\"},\n"
        "    {\"platform\": \"android\", \"case_id\": \"MOB017.STALE_EVENTS\", "
        "\"status\": \"unsupported\", \"reason_code\": \"backend.no_events\"}\n  ]";
    const std::string marker = "\"results\": [";
    const std::size_t at = duplicated.find(marker);
    ASSERT_NE(at, std::string::npos);
    duplicated = duplicated.substr(0u, at) + "\"results\": " + results + "\n}\n";
    EXPECT_FALSE(validate_sdk_contract_json(duplicated, error));
    EXPECT_EQ(error, "duplicate_result");
}

TEST(SdkContractSuiteTest, ParserCoversEscapesUnicodeNumbersAndMalformedInputs) {
    std::string error;
    SdkContractMatrix empty;
    const std::string base = empty.export_json();
    const std::string results_marker = "\"results\": [";
    const std::size_t at = base.find(results_marker);
    ASSERT_NE(at, std::string::npos);
    const std::string prefix = base.substr(0u, at);

    auto with_results = [&](const std::string& results) {
        return prefix + "\"results\": " + results + "\n}\n";
    };

    const std::string escaped =
        "{\"platform\": \"android\", \"case_id\": \"MOB017.STALE_EVENTS\", "
        "\"status\": \"unsupported\", "
        "\"reason_code\": \"A\\u00e9\\u4E2d\\uD83D\\uDE00\\t\\n\\r\\b\\f\\\"\\\\\\/\"}";
    EXPECT_TRUE(validate_sdk_contract_json(with_results("[" + escaped + "]"), error))
        << error;

    // Cover empty containers, booleans, null and numeric grammar in JSON.
    // Unknown root fields reach check_allowed_keys only after successful parsing.
    EXPECT_FALSE(validate_sdk_contract_json(
        prefix + "\"results\": [], \"extra_empty\": {}, \"extra_bool\": true,"
        " \"extra_false\": false, \"extra_null\": null,"
        " \"extra_num\": -12.5e+2\n}\n", error));
    EXPECT_EQ(error, "unknown_field:extra_bool");
    EXPECT_FALSE(validate_sdk_contract_json(
        prefix + "\"results\": [], \"bad_num\": 01\n}\n", error));
    EXPECT_FALSE(validate_sdk_contract_json(
        prefix + "\"results\": [], \"bad_num\": 1.\n}\n", error));
    EXPECT_FALSE(validate_sdk_contract_json(
        prefix + "\"results\": [], \"bad_num\": 1e\n}\n", error));
    EXPECT_FALSE(validate_sdk_contract_json(
        prefix + "\"results\": [], \"bad_num\": -\n}\n", error));
    EXPECT_FALSE(validate_sdk_contract_json("[]", error));
    EXPECT_EQ(error, "root_must_be_object");

    const std::vector<std::string> malformed = {
        "{\"a\" 1}",
        "{\"a\":}",
        "{\"a\": 1,}",
        "{\"a\": 1 \"b\": 2}",
        "{\"a\": [1,}",
        "{\"a\": [1 2]}",
        "{\"a\": \"raw\nnewline\"}",
        "{\"a\": \"\\x\"}",
        "{\"a\": \"\\u12\"}",
        "{\"a\": \"\\uZZZZ\"}",
        "{\"a\": \"\\uD800\"}",
        "{\"a\": \"\\uDC00\"}",
        "{\"a\": \"\\uD800\\u0041\"}",
        "{\"a\": \"\\uD800\\uDC00",
        "{\"a\": \"unterminated",
        "{\"a\": \"\\",
        "tru",
        "fals",
        "nul",
        "@",
    };
    for (const auto& input : malformed) {
        EXPECT_FALSE(validate_sdk_contract_json(input, error)) << input;
        EXPECT_FALSE(error.empty()) << input;
    }
}

TEST(SdkContractSuiteTest, RejectsUnknownEnumValuesAndInvalidEvidenceCharacters) {
    std::string error;
    SdkContractMatrix matrix;
    EXPECT_EQ(contract_status_name(static_cast<ContractStatus>(99)), "unknown");
    EXPECT_EQ(contract_platform_name(static_cast<ContractPlatform>(99)), "unknown");

    EXPECT_FALSE(matrix.record(result(static_cast<ContractPlatform>(99), kFirstCase,
                                      ContractStatus::Untested), error));
    EXPECT_EQ(error, "unknown_platform");
    EXPECT_FALSE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                      static_cast<ContractStatus>(99)), error));
    EXPECT_EQ(error, "unknown_status");
    EXPECT_FALSE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                      ContractStatus::Pass, {}, "ci:falcon!run1"), error));
    EXPECT_EQ(error, "pass_requires_real_evidence:" + std::string(kFirstCase));
}

TEST(SdkContractSuiteTest, JsonEscapeAndAsciiUnicodeEscapeRoundTrip) {
    std::string error;
    SdkContractMatrix matrix;
    const std::string reason = std::string("\"\\\b\f\n\r\t") + '\x01' + " ascii=\\u0041";
    ASSERT_TRUE(matrix.record(result(ContractPlatform::DesktopWindows, kFirstCase,
                                     ContractStatus::Unsupported, reason), error))
        << error;
    const std::string json = matrix.export_json();
    EXPECT_NE(json.find("\\u0001"), std::string::npos);
    EXPECT_TRUE(validate_sdk_contract_json(json, error)) << error;
    EXPECT_NE(json.find("ascii="), std::string::npos);
}

TEST(SdkContractSuiteTest, ValidationRejectsMalformedStructureAndFieldValues) {
    std::string error;
    std::vector<std::string> ids;
    for (const auto& item : sdk_contract_cases()) ids.push_back(item.id);
    ASSERT_EQ(ids.size(), 7u);

    auto case_object = [](const std::string& id) {
        return "{\"id\": \"" + id + "\", \"title\": \"t\", "
               "\"required_capability\": \"c\"}";
    };
    auto cases_array = [&](const std::vector<std::string>& objects) {
        std::string out = "\"cases\": [";
        for (std::size_t i = 0u; i < objects.size(); ++i) {
            if (i != 0u) out += ", ";
            out += objects[i];
        }
        return out + "],\n  ";
    };
    auto document = [](const std::string& cases, const std::string& results) {
        return "{\n  \"schema_version\": 1,\n  " + cases + "\"results\": " + results + "\n}\n";
    };
    auto check = [&](const std::string& text, const std::string& expected) {
        EXPECT_FALSE(validate_sdk_contract_json(text, error)) << text;
        EXPECT_EQ(error, expected) << text;
    };

    std::vector<std::string> objects;
    for (const auto& id : ids) objects.push_back(case_object(id));
    const std::string valid_cases = cases_array(objects);
    EXPECT_TRUE(validate_sdk_contract_json(document(valid_cases, "[]"), error)) << error;

    check("   ", "unexpected_end");
    check("{\"schema_version\": 1, \"results\": []}", "missing_field:cases");
    check(document(cases_array({}), "[]"), "invalid_cases");

    // Case object with unknown field / missing required key fails allowed-keys check.
    auto extra_field = objects;
    extra_field[0] =
        "{\"id\": \"" + ids[0] + "\", \"title\": \"t\", "
        "\"required_capability\": \"c\", \"extra\": 1}";
    check(document(cases_array(extra_field), "[]"), "invalid_cases");
    auto unknown_key = objects;
    unknown_key[0] = "{\"id\": \"" + ids[0] + "\", \"title\": \"t\", \"extra\": \"c\"}";
    check(document(cases_array(unknown_key), "[]"), "unknown_field:extra");

    auto malformed = objects;
    malformed[0] = "1";
    check(document(cases_array(malformed), "[]"), "invalid_case_definition");

    malformed = objects;
    malformed[0] = case_object("MOB017.NOT_A_CASE");
    check(document(cases_array(malformed), "[]"), "unknown_case_definition");

    malformed = objects;
    malformed[1] = malformed[0];
    check(document(cases_array(malformed), "[]"), "duplicate_case_definition");

    check(document(valid_cases, "1"), "invalid_results");
    check(document(valid_cases, "[1]"), "result_must_be_object");

    const std::string result_prefix =
        "{\n  \"schema_version\": 1,\n  " + valid_cases +
        "\"results\": [{\"platform\": \"android\", ";
    check(result_prefix + "\"case_id\": \"MOB017.STALE_EVENTS\"}]}",
          "missing_field:status");
    check(result_prefix + "\"case_id\": \"MOB017.UNKNOWN\", \"status\": \"untested\"}]}",
          "unknown_case");
    check(result_prefix + "\"case_id\": \"MOB017.STALE_EVENTS\", \"status\": \"bogus\"}]}",
          "unknown_status");
    check(result_prefix + "\"case_id\": \"MOB017.STALE_EVENTS\", "
                          "\"status\": \"unsupported\"}]}",
          "reason_code_required");
}

} // namespace
} // namespace falcon
