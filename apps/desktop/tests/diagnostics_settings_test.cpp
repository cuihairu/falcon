#include "pages/settings_page.hpp"
#include "services/diagnostics_store.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTableWidget>

#include <filesystem>
#include <fstream>
#include <string>

namespace {

namespace fs = std::filesystem;

void reset_policy() {
    falcon::desktop::DiagnosticsPolicy policy;
    policy.to_settings();
}

}  // namespace

TEST(DiagnosticsPolicy, DefaultsAndPersistence) {
    reset_policy();
    const auto defaults = falcon::desktop::DiagnosticsPolicy::from_settings();
    EXPECT_TRUE(defaults.crash_collection_enabled);
    EXPECT_TRUE(defaults.stall_monitoring_enabled);
    EXPECT_FALSE(defaults.auto_send_summary_enabled);
    EXPECT_EQ(defaults.retention_days, 30);
    EXPECT_EQ(defaults.max_total_mb, 100);

    falcon::desktop::DiagnosticsPolicy changed;
    changed.crash_collection_enabled = false;
    changed.stall_monitoring_enabled = false;
    changed.auto_send_summary_enabled = true;
    changed.retention_days = 7;
    changed.max_total_mb = 25;
    changed.to_settings();

    const auto loaded = falcon::desktop::DiagnosticsPolicy::from_settings();
    EXPECT_FALSE(loaded.crash_collection_enabled);
    EXPECT_FALSE(loaded.stall_monitoring_enabled);
    EXPECT_TRUE(loaded.auto_send_summary_enabled);
    EXPECT_EQ(loaded.retention_days, 7);
    EXPECT_EQ(loaded.max_total_mb, 25);
    reset_policy();
}

TEST(DiagnosticsStore, DisabledPolicyWritesNothingAndReportsCanBeManaged) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const fs::path dir = root.path().toStdString();

    auto policy = falcon::desktop::DiagnosticsPolicy::from_settings();
    policy.stall_monitoring_enabled = false;
    EXPECT_TRUE(falcon::desktop::DiagnosticsStore::append_stall_report(
                    dir, policy, "must not be written").empty());
    EXPECT_TRUE(falcon::desktop::DiagnosticsStore::list(dir).empty());

    policy.stall_monitoring_enabled = true;
    policy.retention_days = 0;
    policy.max_total_mb = 10;
    const auto id = falcon::desktop::DiagnosticsStore::append_stall_report(
        dir, policy, "main thread stalled 220 ms");
    ASSERT_FALSE(id.empty());

    {
        std::ofstream raw(falcon::desktop::DiagnosticsStore::raw_path(dir, id),
                          std::ios::binary);
        raw << "dump";
    }
    auto reports = falcon::desktop::DiagnosticsStore::list(dir);
    ASSERT_EQ(reports.size(), 1u);
    EXPECT_EQ(reports[0].id, id);
    EXPECT_EQ(reports[0].kind, "stall");
    EXPECT_TRUE(reports[0].has_raw);

    const fs::path summary_target = dir / "exported.json";
    std::string error;
    ASSERT_TRUE(falcon::desktop::DiagnosticsStore::export_report(
        dir, id, summary_target, false, error));
    EXPECT_TRUE(fs::exists(summary_target));
    EXPECT_FALSE(fs::exists(dir / "exported.dmp"));

    const fs::path raw_export_target = dir / "exported-with-raw.json";
    ASSERT_TRUE(falcon::desktop::DiagnosticsStore::export_report(
        dir, id, raw_export_target, true, error)) << error;
    EXPECT_TRUE(fs::exists(dir / "exported-with-raw.dmp"));

    EXPECT_TRUE(falcon::desktop::DiagnosticsStore::remove_report(dir, id));
    EXPECT_TRUE(falcon::desktop::DiagnosticsStore::list(dir).empty());

    falcon::desktop::DiagnosticsStore::append_stall_report(dir, policy, "one");
    falcon::desktop::DiagnosticsStore::append_stall_report(dir, policy, "two");
    EXPECT_EQ(falcon::desktop::DiagnosticsStore::list(dir).size(), 2u);
    falcon::desktop::DiagnosticsStore::clear_reports(dir);
    EXPECT_TRUE(falcon::desktop::DiagnosticsStore::list(dir).empty());
}

TEST(DiagnosticsStore, RetentionAndCapacityApplyOffline) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const fs::path dir = root.path().toStdString();

    auto policy = falcon::desktop::DiagnosticsPolicy::from_settings();
    policy.retention_days = 1;
    policy.max_total_mb = 10;

    const auto stale = falcon::desktop::DiagnosticsStore::append_stall_report(
        dir, policy, "old report");
    ASSERT_FALSE(stale.empty());
    fs::last_write_time(dir / (stale + ".json"),
                        fs::file_time_type::clock::now() - std::chrono::hours(48));

    const auto fresh = falcon::desktop::DiagnosticsStore::append_stall_report(
        dir, policy, "fresh report");
    ASSERT_FALSE(fresh.empty());
    auto reports = falcon::desktop::DiagnosticsStore::list(dir);
    ASSERT_EQ(reports.size(), 1u);
    EXPECT_EQ(reports[0].id, fresh);

    policy.retention_days = 0;
    policy.max_total_mb = 1;
    const std::string oversized(2 * 1024 * 1024, 'x');
    falcon::desktop::DiagnosticsStore::append_stall_report(dir, policy, oversized);
    EXPECT_TRUE(falcon::desktop::DiagnosticsStore::list(dir).empty());
}

TEST(SettingsPageDiagnostics, ControlsAndReportListRoundTrip) {
    reset_policy();
    falcon::desktop::SettingsPage page;

    auto* crash = page.findChild<QCheckBox*>(QStringLiteral("diagnosticsCrashCollection"));
    auto* stall = page.findChild<QCheckBox*>(QStringLiteral("diagnosticsStallMonitoring"));
    auto* send = page.findChild<QCheckBox*>(QStringLiteral("diagnosticsAutoSend"));
    auto* retention = page.findChild<QSpinBox*>(QStringLiteral("diagnosticsRetentionDays"));
    auto* capacity = page.findChild<QSpinBox*>(QStringLiteral("diagnosticsCapacityMb"));
    auto* table = page.findChild<QTableWidget*>(QStringLiteral("diagnosticsTable"));
    ASSERT_NE(crash, nullptr);
    ASSERT_NE(stall, nullptr);
    ASSERT_NE(send, nullptr);
    ASSERT_NE(retention, nullptr);
    ASSERT_NE(capacity, nullptr);
    ASSERT_NE(table, nullptr);

    EXPECT_TRUE(page.is_diagnostics_crash_collection_enabled());
    EXPECT_TRUE(page.is_diagnostics_stall_monitoring_enabled());
    EXPECT_FALSE(page.is_diagnostics_auto_send_enabled());

    page.set_diagnostics_crash_collection_enabled(false);
    page.set_diagnostics_stall_monitoring_enabled(false);
    page.set_diagnostics_auto_send_enabled(true);
    page.set_diagnostics_retention_days(7);
    page.set_diagnostics_capacity_mb(25);
    EXPECT_FALSE(page.is_diagnostics_crash_collection_enabled());
    EXPECT_FALSE(page.is_diagnostics_stall_monitoring_enabled());
    EXPECT_TRUE(page.is_diagnostics_auto_send_enabled());
    EXPECT_EQ(page.get_diagnostics_retention_days(), 7);
    EXPECT_EQ(page.get_diagnostics_capacity_mb(), 25);

    auto policy = falcon::desktop::DiagnosticsPolicy::from_settings();
    policy.stall_monitoring_enabled = true;
    policy.retention_days = 0;
    policy.max_total_mb = 100;
    const auto dir = falcon::desktop::DiagnosticsPolicy::default_directory();
    falcon::desktop::DiagnosticsStore::clear_reports(dir);
    const auto id = falcon::desktop::DiagnosticsStore::append_stall_report(
        dir, policy, "ui-visible report");
    ASSERT_FALSE(id.empty());

    page.refresh_diagnostics_reports();
    ASSERT_GE(table->rowCount(), 1);
    EXPECT_EQ(table->item(0, 1)->text(), QStringLiteral("主线程卡顿"));
    EXPECT_EQ(table->item(0, 0)->data(Qt::UserRole).toString().toStdString(), id);
    falcon::desktop::DiagnosticsStore::clear_reports(dir);
    reset_policy();
}

int main(int argc, char** argv) {
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QTemporaryDir config_root;
    qputenv("XDG_CONFIG_HOME", config_root.path().toUtf8());
    qputenv("XDG_DATA_HOME", config_root.path().toUtf8());
    QApplication app(argc, argv);
    if (!config_root.isValid()) return 1;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, config_root.path());
    QStandardPaths::setTestModeEnabled(true);
    QCoreApplication::setOrganizationName(QStringLiteral("FalconTeam"));
    QCoreApplication::setApplicationName(QStringLiteral("Falcon"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
