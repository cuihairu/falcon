#include "pages/settings_page.hpp"
#include "widgets/ui_components.hpp"
#include "pages/download_page.hpp"
#include "services/diagnostics_store.hpp"
#include "services/diagnostics_uploader.hpp"

#include <gtest/gtest.h>

#include <QApplication>
#include <QCheckBox>
#include <QCoreApplication>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QGroupBox>
#include <QLabel>
#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QNetworkAccessManager>
#include <QPushButton>
#include <QSettings>
#include <QSpinBox>
#include <QStandardPaths>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTableWidget>
#include <QThread>
#include <QTimer>

#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

namespace {

namespace fs = std::filesystem;

void reset_policy() {
    falcon::desktop::DiagnosticsPolicy policy;
    policy.to_settings();
}

class FakeDiagnosticsServer final : public QTcpServer {
public:
    QStringList paths;
    QList<QByteArray> bodies;

    void clear() {
        paths.clear();
        bodies.clear();
    }
};

void pump_events(int duration_ms) {
    QElapsedTimer timer;
    timer.start();
    while (timer.elapsed() < duration_ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
}

bool wait_until(const std::function<bool()>& predicate, int timeout_ms = 4000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate() && timer.elapsed() < timeout_ms) {
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return predicate();
}

void accept_diagnostics_connection(FakeDiagnosticsServer& server, bool fail = false) {
    QTcpSocket* socket = server.nextPendingConnection();
    if (!socket) return;
    auto* buffer = new QByteArray();
    QObject::connect(socket, &QTcpSocket::readyRead, socket, [socket, buffer, &server, fail] {
        *buffer += socket->readAll();
        const int header_end = buffer->indexOf("\r\n\r\n");
        if (header_end < 0) return;

        int content_length = 0;
        const QList<QByteArray> lines = buffer->left(header_end).split('\n');
        for (const QByteArray& line : lines) {
            if (line.startsWith("Content-Length:")) {
                content_length = line.mid(15).trimmed().toInt();
            }
        }
        const int body_start = header_end + 4;
        if (buffer->size() < body_start + content_length) return;

        const QByteArray body = buffer->mid(body_start, content_length);
        const QByteArray request_line = lines.value(0).trimmed();
        const QByteArray path = request_line.split(' ').value(1);
        server.paths.append(QString::fromLatin1(path));
        server.bodies.append(body);

        if (fail) {
            socket->disconnectFromHost();
            return;
        }
        const QByteArray response =
            "HTTP/1.1 201 Created\r\n"
            "Content-Type: application/json\r\n"
            "Content-Length: 2\r\n"
            "Connection: close\r\n\r\n{}";
        socket->write(response);
        socket->flush();
        socket->disconnectFromHost();
        QTimer::singleShot(0, socket, &QObject::deleteLater);
    });
    QObject::connect(socket, &QTcpSocket::disconnected, socket, [socket, buffer] {
        delete buffer;
        socket->deleteLater();
    });
}

QJsonObject write_report(const fs::path& dir, const QString& id) {
    QJsonObject report;
    report.insert(QStringLiteral("id"), id);
    report.insert(QStringLiteral("kind"), QStringLiteral("stall"));
    report.insert(QStringLiteral("created_at"), QStringLiteral("2026-12-20T10:00:00"));
    report.insert(QStringLiteral("summary"), QStringLiteral("main thread stalled 220 ms"));
    QJsonArray frames;
    frames.append(QStringLiteral("falcon::tick at 0x249e0"));
    report.insert(QStringLiteral("frames"), frames);
    const QByteArray json = QJsonDocument(report).toJson(QJsonDocument::Compact);
    const QString path = QString::fromStdString((dir / (id.toStdString() + ".json")).string());
    QFile file(path);
    if (file.open(QIODevice::WriteOnly)) file.write(json);
    return report;
}

falcon::desktop::DiagnosticsUploadConfig config_for(FakeDiagnosticsServer& server,
                                                    const QString& install_id) {
    falcon::desktop::DiagnosticsUploadConfig config;
    config.enabled = true;
    config.endpoint = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
    config.install_id = install_id;
    config.max_attempts = 3;
    config.retry_interval_ms = 100;
    config.sweep_interval_ms = 100000;
    return config;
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
    auto* endpoint = page.findChild<QLineEdit*>(QStringLiteral("diagnosticsEndpoint"));
    auto* withdraw = page.findChild<QPushButton*>(QStringLiteral("diagnosticsWithdraw"));
    auto* retention = page.findChild<QSpinBox*>(QStringLiteral("diagnosticsRetentionDays"));
    auto* capacity = page.findChild<QSpinBox*>(QStringLiteral("diagnosticsCapacityMb"));
    auto* table = page.findChild<QTableWidget*>(QStringLiteral("diagnosticsTable"));
    ASSERT_NE(crash, nullptr);
    ASSERT_NE(stall, nullptr);
    ASSERT_NE(send, nullptr);
    ASSERT_NE(endpoint, nullptr);
    ASSERT_NE(withdraw, nullptr);
    ASSERT_NE(retention, nullptr);
    ASSERT_NE(capacity, nullptr);
    ASSERT_NE(table, nullptr);

    // UIP-025: the diagnostics card is a renamed advanced sub-section whose
    // rows follow the shared settings-row shape.
    QGroupBox* diagnostics_card = nullptr;
    for (auto* group : page.findChildren<QGroupBox*>()) {
        if (group->title() == QStringLiteral("诊断与崩溃报告")) diagnostics_card = group;
    }
    ASSERT_NE(diagnostics_card, nullptr) << "诊断子区应更名为「诊断与崩溃报告」";
    EXPECT_NE(dynamic_cast<falcon::desktop::ui::SwitchButton*>(crash), nullptr)
        << "诊断开关应改无文字拨杆";
    EXPECT_TRUE(crash->text().isEmpty());
    int row_titles = 0;
    for (auto* label : diagnostics_card->findChildren<QLabel*>(QStringLiteral("settingsRowTitle")))
        ++row_titles;
    EXPECT_GE(row_titles, 3) << "诊断行标题应挂 settingsRowTitle";

    EXPECT_TRUE(page.is_diagnostics_crash_collection_enabled());
    EXPECT_TRUE(page.is_diagnostics_stall_monitoring_enabled());
    EXPECT_FALSE(page.is_diagnostics_auto_send_enabled());

    page.set_diagnostics_crash_collection_enabled(false);
    page.set_diagnostics_stall_monitoring_enabled(false);
    page.set_diagnostics_auto_send_enabled(true);
    page.set_diagnostics_upload_endpoint(QStringLiteral("http://127.0.0.1:8791"));
    page.set_diagnostics_retention_days(7);
    page.set_diagnostics_capacity_mb(25);
    EXPECT_FALSE(page.is_diagnostics_crash_collection_enabled());
    EXPECT_FALSE(page.is_diagnostics_stall_monitoring_enabled());
    EXPECT_TRUE(page.is_diagnostics_auto_send_enabled());
    EXPECT_EQ(page.get_diagnostics_upload_endpoint(), QStringLiteral("http://127.0.0.1:8791"));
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

TEST(DiagnosticsUploader, SanitizerRejectsRawFieldsAndKeepsSummary) {
    QJsonObject report;
    report.insert(QStringLiteral("id"), QStringLiteral("stall-sanitize"));
    report.insert(QStringLiteral("kind"), QStringLiteral("stall"));
    report.insert(QStringLiteral("created_at"), QStringLiteral("2026-12-20T10:00:00"));
    report.insert(QStringLiteral("summary"), QStringLiteral("main thread stalled 220 ms"));
    report.insert(QStringLiteral("raw_dump"), QStringLiteral("must not upload"));
    const QByteArray json = QJsonDocument(report).toJson(QJsonDocument::Compact);

    QString error;
    EXPECT_TRUE(falcon::desktop::DiagnosticsUploader::sanitize_summary(
                    json, QStringLiteral("install-1"), &error).isEmpty());
    EXPECT_FALSE(error.isEmpty());

    report.remove(QStringLiteral("raw_dump"));
    const QJsonObject clean = falcon::desktop::DiagnosticsUploader::sanitize_summary(
        QJsonDocument(report).toJson(QJsonDocument::Compact),
        QStringLiteral("install-1"), &error);
    EXPECT_TRUE(error.isEmpty());
    EXPECT_EQ(clean.value(QStringLiteral("id")).toString(), QStringLiteral("stall-sanitize"));
    EXPECT_EQ(clean.value(QStringLiteral("install_id")).toString(),
              QStringLiteral("install-1"));
    EXPECT_FALSE(clean.contains(QStringLiteral("raw_dump")));
    EXPECT_FALSE(clean.contains(QStringLiteral("path")));
}

TEST(DiagnosticsUploader, OptInUploadsOnceAndWithdrawClearsLedger) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const fs::path dir = root.path().toStdString();

    FakeDiagnosticsServer server;
    ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server] { accept_diagnostics_connection(server); });

    write_report(dir, QStringLiteral("stall-upload"));
    falcon::desktop::DiagnosticsUploader uploader(nullptr, dir);
    uploader.configure(config_for(server, QStringLiteral("install-upload")));

    ASSERT_TRUE(wait_until([&] { return uploader.sent_count() == 1; }));
    ASSERT_EQ(server.bodies.size(), 1);
    EXPECT_EQ(server.paths.value(0), QStringLiteral("/v1/reports"));
    const QJsonObject sent =
        QJsonDocument::fromJson(server.bodies.value(0)).object();
    EXPECT_EQ(sent.value(QStringLiteral("id")).toString(), QStringLiteral("stall-upload"));
    EXPECT_EQ(sent.value(QStringLiteral("install_id")).toString(),
              QStringLiteral("install-upload"));
    EXPECT_FALSE(sent.contains(QStringLiteral("raw")));

    uploader.enqueue_report(QStringLiteral("stall-upload"));
    pump_events(200);
    EXPECT_EQ(server.bodies.size(), 1);

    uploader.withdraw_all();
    ASSERT_TRUE(wait_until([&] { return !uploader.withdraw_pending(); }));
    ASSERT_EQ(server.bodies.size(), 2);
    EXPECT_EQ(server.paths.value(1), QStringLiteral("/v1/withdraw"));
    const QJsonObject withdraw =
        QJsonDocument::fromJson(server.bodies.value(1)).object();
    EXPECT_EQ(withdraw.value(QStringLiteral("install_id")).toString(),
              QStringLiteral("install-upload"));
    EXPECT_EQ(uploader.sent_count(), 0);
}

TEST(DiagnosticsUploader, FailedUploadRetriesWhenServiceReturns) {
    QTemporaryDir root;
    ASSERT_TRUE(root.isValid());
    const fs::path dir = root.path().toStdString();

    FakeDiagnosticsServer server;
    ASSERT_TRUE(server.listen(QHostAddress::LocalHost, 0));
    const quint16 port = server.serverPort();
    server.close();

    write_report(dir, QStringLiteral("stall-retry"));
    falcon::desktop::DiagnosticsUploader uploader(nullptr, dir);
    auto config = config_for(server, QStringLiteral("install-retry"));
    config.endpoint = QStringLiteral("http://127.0.0.1:%1").arg(port);
    uploader.configure(config);

    // Keep the endpoint offline past the first failing attempt.
    pump_events(350);
    EXPECT_EQ(uploader.sent_count(), 0);
    ASSERT_TRUE(server.listen(QHostAddress::LocalHost, port));
    QObject::connect(&server, &QTcpServer::newConnection, &server,
                     [&server] { accept_diagnostics_connection(server); });

    ASSERT_TRUE(wait_until([&] { return uploader.sent_count() == 1; }));
    ASSERT_EQ(server.bodies.size(), 1);
    const QJsonObject sent =
        QJsonDocument::fromJson(server.bodies.value(0)).object();
    EXPECT_EQ(sent.value(QStringLiteral("id")).toString(), QStringLiteral("stall-retry"));
}

TEST(DiagnosticsSettingsPage, PlaybackBufferSpinHonestAndPlayTooltipShowsProgress) {
    QSettings().setValue(QStringLiteral("playback/stream_enabled"), true);
    {
        falcon::desktop::SettingsPage page;
        auto* spin = page.findChild<QSpinBox*>(QStringLiteral("playbackBufferSpin"));
        ASSERT_NE(spin, nullptr);
        EXPECT_FALSE(spin->isEnabled()) << "未生效的缓冲阈值必须禁用";
        EXPECT_TRUE(spin->toolTip().contains(QString::fromUtf8("缓冲阈值暂未生效")));
        bool note_found = false;
        for (const auto* label : page.findChildren<QLabel*>()) {
            if (label->text().contains(QString::fromUtf8("当前直接调起外部播放器，缓冲阈值暂未生效"))) {
                note_found = true;
                break;
            }
        }
        EXPECT_TRUE(note_found);
    }

    falcon::desktop::DownloadPage page;
    falcon::daemon::rpc::TaskSnapshot snap;
    snap.id = 42;
    snap.url = "https://example.com/movie.mp4";
    snap.output_path = "C:/downloads/movie.mp4";
    snap.status = falcon::TaskStatus::Downloading;
    snap.total_bytes = 1000;
    snap.downloaded_bytes = 420;
    snap.progress = 0.42;
    page.update_tasks({snap});
    QAbstractButton* play_button = nullptr;
    for (auto* button : page.findChildren<QAbstractButton*>()) {
        if (button->text() == QStringLiteral("播放")) play_button = button;
    }
    const auto buttons = play_button ? QList<QAbstractButton*>{play_button}
                                     : QList<QAbstractButton*>{};
    ASSERT_FALSE(buttons.isEmpty());
    EXPECT_EQ(buttons.first()->text(), QStringLiteral("播放")) << "播放钮应带文字";
    EXPECT_FALSE(buttons.first()->icon().isNull()) << "播放钮应带图标";
    EXPECT_TRUE(buttons.first()->toolTip().contains(QString::fromUtf8("边下边播 · 已下载 42%")))
        << buttons.first()->toolTip().toStdString();
}

TEST(DiagnosticsSettingsPage, ResetToDefaultsEmitsSignalsAndPersistsGeneralAndPlayback) {
    QSettings settings;
    settings.setValue(QStringLiteral("general/startup_page"), 1);
    settings.setValue(QStringLiteral("general/close_to_tray"), false);
    settings.setValue(QStringLiteral("desktop/file_manager_entry_enabled"), true);
    settings.setValue(QStringLiteral("playback/player"), 3);
    settings.setValue(QStringLiteral("playback/custom_path"), QStringLiteral("C:/custom/player.exe"));
    settings.setValue(QStringLiteral("playback/stream_enabled"), false);
    settings.setValue(QStringLiteral("playback/buffer_seconds"), 42);
    settings.setValue(QStringLiteral("float_policy"), 0);

    falcon::desktop::SettingsPage page;
    page.set_cross_device_feature_enabled(false);
    page.set_account_feature_enabled(false);
    page.set_stats_bar_enabled(false);
    page.set_startup_page(1);
    page.set_close_to_tray_enabled(false);
    page.set_float_policy(0);
    page.set_action_when_completed(1);

    int cross_sig = -1, account_sig = -1, stats_sig = -1;
    int changed_count = 0;
    QObject::connect(&page, &falcon::desktop::SettingsPage::cross_device_feature_toggled,
                     [&cross_sig](bool on) { cross_sig = on ? 1 : 0; });
    QObject::connect(&page, &falcon::desktop::SettingsPage::account_feature_toggled,
                     [&account_sig](bool on) { account_sig = on ? 1 : 0; });
    QObject::connect(&page, &falcon::desktop::SettingsPage::stats_bar_toggled,
                     [&stats_sig](bool on) { stats_sig = on ? 1 : 0; });
    QObject::connect(&page, &falcon::desktop::SettingsPage::settings_changed,
                     [&changed_count]() { ++changed_count; });

    ASSERT_TRUE(QMetaObject::invokeMethod(&page, "reset_to_defaults", Qt::DirectConnection));

    EXPECT_EQ(cross_sig, 1);
    EXPECT_EQ(account_sig, 1);
    EXPECT_EQ(stats_sig, 1);
    EXPECT_GE(changed_count, 1) << "重置末尾须调 apply_settings 触发 settings_changed";
    EXPECT_TRUE(page.is_cross_device_feature_enabled());
    EXPECT_TRUE(page.is_account_feature_enabled());
    EXPECT_EQ(page.startup_page(), 0);
    EXPECT_TRUE(page.is_close_to_tray_enabled());
    EXPECT_EQ(page.float_policy(), 1);
    EXPECT_EQ(page.get_action_when_completed(), 3);

    QSettings reloaded;
    EXPECT_EQ(reloaded.value(QStringLiteral("general/startup_page")).toInt(), 0);
    EXPECT_TRUE(reloaded.value(QStringLiteral("general/close_to_tray")).toBool());
    EXPECT_FALSE(reloaded.value(QStringLiteral("desktop/file_manager_entry_enabled")).toBool());
    EXPECT_EQ(reloaded.value(QStringLiteral("playback/player")).toInt(), 0);
    EXPECT_EQ(reloaded.value(QStringLiteral("playback/custom_path")).toString(), QString());
    EXPECT_TRUE(reloaded.value(QStringLiteral("playback/stream_enabled")).toBool());
    EXPECT_EQ(reloaded.value(QStringLiteral("playback/buffer_seconds")).toInt(), 5);
    EXPECT_EQ(reloaded.value(QStringLiteral("float_policy")).toInt(), 1);
}

// 形态分段：隐藏 combo 是数据模型，程序化 setter 也要同步高亮（UIP-018）
TEST(DiagnosticsSettingsPage, FloatShapeSetterKeepsSegmentedHighlightInSync) {
    falcon::desktop::SettingsPage page;

    QList<QPushButton*> shape_buttons;
    for (auto* button : page.findChildren<QPushButton*>(QStringLiteral("viewSegmentButton"))) {
        if (button->text() == QStringLiteral("六边形紧凑")
            || button->text() == QStringLiteral("长方形详情"))
            shape_buttons.append(button);
    }
    ASSERT_EQ(shape_buttons.size(), 2) << "形态分段应有紧凑/详情两枚按钮";

    page.set_float_shape_compact(true);
    EXPECT_TRUE(shape_buttons.at(0)->isChecked()) << "紧凑态应高亮六边形紧凑";
    EXPECT_FALSE(shape_buttons.at(1)->isChecked());
    EXPECT_TRUE(page.is_float_shape_compact());

    page.set_float_shape_compact(false);
    EXPECT_FALSE(shape_buttons.at(0)->isChecked());
    EXPECT_TRUE(shape_buttons.at(1)->isChecked()) << "详情态应高亮长方形详情";
    EXPECT_FALSE(page.is_float_shape_compact());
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
