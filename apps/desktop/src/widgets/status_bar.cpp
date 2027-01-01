/**
 * @file status_bar.cpp
 * @brief Status Bar Implementation
 * @author Falcon Team
 * @date 2026-04-15
 */

#include "status_bar.hpp"

#include <QHBoxLayout>
#include <QSettings>
#include <QMenu>
#include "utils/icon_utils.hpp"

namespace falcon::desktop {

namespace {
constexpr int kStatusBarHeight = 28;
// Chip order matches set_status_chips() parameters and the chipStatus
// attribute-selector keys in fluent_*.qss.
constexpr const char* kChipKeys[] = {"running", "done", "warn", "failed"};
} // namespace

StatusBar::StatusBar(QWidget* parent)
    : QWidget(parent)
    , main_layout_(nullptr)
    , speed_label_(nullptr)
    , task_count_label_(nullptr)
    , status_chips_{}
{
    setup_ui();
}

StatusBar::~StatusBar() = default;

void StatusBar::setup_ui()
{
    setFixedHeight(kStatusBarHeight);
    setObjectName("statusBar");
    // Plain QWidget does not paint stylesheet backgrounds or borders unless
    // styled background is enabled; the prototype's tinted status bar and its
    // 1px top divider depend on this attribute.
    setAttribute(Qt::WA_StyledBackground, true);

    main_layout_ = new QHBoxLayout(this);
    // A 1px top offset compensates for the 1px top divider so centered entries
    // keep symmetric 4px clearance inside the fixed 28px bar.
    main_layout_->setContentsMargins(16, 1, 16, 0);
    main_layout_->setAlignment(Qt::AlignVCenter);
    main_layout_->setSpacing(3);
    const auto item = [this](const QString& key, const QString& label, const QString& page = {}) {
        auto* button = new QPushButton(label, this);
        button->setObjectName("statusAction");
        button->setProperty("section", key);
        // Pin the height so font-metric differences never shift the 4px
        // vertical clearance inside the fixed 28px bar.
        button->setFixedHeight(20);
        button->setCursor(Qt::PointingHandCursor);
        if (!page.isEmpty()) connect(button, &QPushButton::clicked, this, [this, page] {
            emit pageRequested(page);
        });
        main_layout_->addWidget(button);
        return button;
    };
    speed_label_ = item("down", tr("下载 0 B/s"));
    speed_label_->setIcon(icons::themed(icons::Id::Download, icons::ColorRole::Accent));
    task_count_label_ = item("down", tr("0 项"), "download-card");
    upload_speed_ = item("up", tr("上传 0 B/s"));
    upload_speed_->setIcon(icons::themed(icons::Id::Upload, icons::ColorRole::Success));
    upload_count_ = item("up", tr("0 项"), "active-uploads");
    seeding_count_ = item("seed", tr("做种 0"), "seeding");
    seeding_count_->setIcon(icons::themed(icons::Id::Seed, icons::ColorRole::TextSecondary));
    connect(speed_label_, &QPushButton::clicked, this, [this] { emit rateClicked(false); });
    connect(upload_speed_, &QPushButton::clicked, this, [this] { emit rateClicked(true); });
    // Semantic status badges keep success/warn/danger/accent tokens present on
    // the main window. Attributes are set at construction so QSS attribute
    // selectors match on polish; zero-count chips stay hidden.
    for (int i = 0; i < 4; ++i) {
        status_chips_[i] = new QLabel(this);
        status_chips_[i]->setObjectName("statusChip");
        status_chips_[i]->setProperty("chipStatus", QLatin1String(kChipKeys[i]));
        status_chips_[i]->hide();
        main_layout_->addWidget(status_chips_[i]);
    }

    main_layout_->addStretch();
    shares_ = item("shares", tr("分享"), "share-management");
    shares_->setIcon(icons::themed(icons::Id::Link, icons::ColorRole::TextSecondary));
    devices_ = item("devices", tr("存储节点"), "nas-nodes");
    devices_->setIcon(icons::themed(icons::Id::Server, icons::ColorRole::TextSecondary));
    engine_ = item("engine", tr("本地引擎"), "settings-connection");
    // UIP-004: live status dot next to the engine entry, recolored by MainWindow
    // with the semantic success/danger token of the daemon connection state.
    engine_dot_ = new QLabel(this);
    engine_dot_->setObjectName("engineStatusDot");
    engine_dot_->setText(QStringLiteral("\u25CF"));
    engine_dot_->setStyleSheet(QStringLiteral("background: transparent; border: none;"));
    main_layout_->addWidget(engine_dot_);
    auto* more = item({}, "•••");
    more->setAccessibleName(tr("自定义状态栏"));
    connect(more, &QPushButton::clicked, this, [this, more] {
        auto* menu = build_customize_menu(this);
        // UIP-005: pop above the anchor instead of covering the status bar.
        menu->exec(more->mapToGlobal(QPoint(0, -menu->sizeHint().height())));
        delete menu;
    });
    // UIP-005: right-click anywhere on the status bar reuses the same menu,
    // anchored above the cursor like the prototype's status context menu.
    setContextMenuPolicy(Qt::CustomContextMenu);
    connect(this, &QWidget::customContextMenuRequested, this, [this](const QPoint& pos) {
        auto* menu = build_customize_menu(this);
        menu->exec(mapToGlobal(pos) - QPoint(0, menu->sizeHint().height()));
        delete menu;
    });
    sync_visibility();
}

QMenu* StatusBar::build_customize_menu(QWidget* parent)
{
    auto* menu = new QMenu(parent);
    const QStringList keys = {"down", "up", "seed", "shares", "devices", "engine", "states"};
    const QStringList labels = {tr("下载"), tr("上传"), tr("做种"), tr("分享"),
                                tr("设备"), tr("引擎"), tr("任务状态")};
    for (int i = 0; i < keys.size(); ++i) {
        auto* action = menu->addAction(labels.at(i));
        action->setCheckable(true);
        const auto key = "desktop/status/" + keys.at(i);
        action->setChecked(QSettings().value(key, i <= 6).toBool());
        connect(action, &QAction::toggled, this, [this, key](bool enabled) {
            QSettings().setValue(key, enabled);
            sync_visibility();
        });
    }
    menu->addSeparator();
    connect(menu->addAction(tr("恢复默认显示")), &QAction::triggered, this, [this] {
        QSettings().remove("desktop/status");
        sync_visibility();
    });
    return menu;
}

void StatusBar::set_download_speed(uint64_t bytes_per_second)
{
    speed_label_->setText(tr("下载 %1").arg(format_speed(bytes_per_second)));
}

void StatusBar::set_task_counts(int downloading, int completed)
{
    task_count_label_->setText(tr("%1 项").arg(downloading));
    task_count_label_->setToolTip(tr("下载中 %1 项，已停止 %2 项").arg(downloading).arg(completed));
}

void StatusBar::set_upload_speed(uint64_t bytes_per_second)
{
    upload_speed_->setText(tr("上传 %1").arg(format_speed(bytes_per_second)));
}

void StatusBar::set_upload_counts(int uploading, int seeding)
{
    upload_count_->setText(tr("%1 项").arg(uploading));
    seeding_count_->setText(tr("做种 %1").arg(seeding));
}

void StatusBar::set_engine(bool remote)
{
    engine_->setText(remote ? tr("远程引擎") : tr("本地引擎"));
}

void StatusBar::set_engine_online(bool online, const QColor& color)
{
    engine_dot_->setProperty("engineStatus", online ? "online" : "offline");
    engine_dot_->setStyleSheet(
        QStringLiteral("color: %1; background: transparent; border: none; font-size: 9px;")
            .arg(color.name()));
}

void StatusBar::set_groups_enabled(bool devices, bool account)
{
    devices_enabled_ = devices;
    shares_enabled_ = account;
    sync_visibility();
}

void StatusBar::sync_visibility()
{
    QSettings settings;
    for (auto* b : findChildren<QPushButton*>("statusAction")) {
        const auto key = b->property("section").toString();
        if (key.isEmpty()) continue;
        b->setVisible((b != devices_ || devices_enabled_) && (b != shares_ || shares_enabled_) &&
                      settings.value("desktop/status/" + key, true).toBool());
    }
    const bool states = settings.value("desktop/status/states", false).toBool();
    for (auto* chip : status_chips_) chip->setVisible(states && !chip->text().isEmpty());
}

void StatusBar::set_status_chips(int running, int done, int warn, int failed)
{
    const int counts[] = {running, done, warn, failed};
    const QString names[] = {tr("下载中"), tr("已完成"), tr("暂停/取消"), tr("失败")};
    for (int i = 0; i < 4; ++i) {
        if (counts[i] > 0) {
            status_chips_[i]->setText(
                QStringLiteral("● %1 %2").arg(names[i]).arg(counts[i]));
            status_chips_[i]->setVisible(QSettings().value("desktop/status/states", true).toBool());
        } else {
            status_chips_[i]->clear();
            status_chips_[i]->hide();
        }
    }
}

QString StatusBar::format_speed(uint64_t bytes_per_second)
{
    if (bytes_per_second == 0) {
        return "0 B/s";
    }

    const char* units[] = {"B/s", "KB/s", "MB/s", "GB/s"};
    int unit = 0;
    double speed = static_cast<double>(bytes_per_second);

    while (speed >= 1024.0 && unit < 3) {
        speed /= 1024.0;
        ++unit;
    }

    if (unit == 0) {
        return QString("%1 B/s").arg(bytes_per_second);
    }

    return QString("%1 %2").arg(speed, 0, 'f', 1).arg(units[unit]);
}

} // namespace falcon::desktop
