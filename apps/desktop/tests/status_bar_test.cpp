/**
 * @file status_bar_test.cpp
 * @brief StatusBar 语义状态徽标回归测试（UI-ELEVATION-001 三轮）
 *
 * 钉住主界面语义色常驻消费点的契约：
 * - 四枚徽标按 chipStatus 四键存在，objectName 与 QSS 选择器对应
 * - 零计数徽标全部隐藏（空会话状态栏保持干净）
 * - 非零计数显示且文本携带 ● 前缀 / 状态名 / 计数
 * - 计数回落 0 后对应徽标重新隐藏
 *
 * 自定义 main（QApplication + offscreen 回落），与 page/theme 测试同口径。
 */

#include "widgets/status_bar.hpp"

#include <QApplication>
#include <QLabel>
#include <QMenu>
#include <gtest/gtest.h>

namespace falcon::desktop {
namespace {

constexpr const char* kChipKeys[] = {"running", "done", "warn", "failed"};

QLabel* find_chip(const StatusBar& bar, const QString& key)
{
    for (QLabel* label : bar.findChildren<QLabel*>()) {
        if (label->objectName() == QLatin1String("statusChip")
            && label->property("chipStatus").toString() == key) {
            return label;
        }
    }
    return nullptr;
}

} // namespace

// chipStatus 动态属性四键与 fluent_*.qss 属性选择器一一对应；QSS 在
// polish 期按创建期属性匹配，键序/键名回归即样式契约回归。
TEST(StatusBarChips, ChipsExistWithQssAttributeKeys)
{
    StatusBar bar;
    for (const char* key : kChipKeys) {
        QLabel* chip = find_chip(bar, QLatin1String(key));
        ASSERT_NE(chip, nullptr) << "missing chip: " << key;
        EXPECT_EQ(chip->objectName(), QLatin1String("statusChip"));
    }
}

// 空会话（全零计数）四枚徽标全部隐藏，状态栏只剩速度/任务计数。
TEST(StatusBarChips, ZeroCountsHideAllChips)
{
    StatusBar bar;
    bar.set_status_chips(0, 0, 0, 0);
    for (const char* key : kChipKeys) {
        QLabel* chip = find_chip(bar, QLatin1String(key));
        ASSERT_NE(chip, nullptr);
        EXPECT_FALSE(chip->isVisible()) << key << " should stay hidden";
    }
}

// 非零计数显示徽标，文本携带 ● 前缀、状态名与计数。
TEST(StatusBarChips, NonzeroCountsShowChipWithDotAndCount)
{
    StatusBar bar;
    bar.show();
    bar.set_status_chips(2, 3, 1, 4);

    const struct { const char* key; int count; } cases[] = {
        {"running", 2}, {"done", 3}, {"warn", 1}, {"failed", 4},
    };
    for (const auto& c : cases) {
        QLabel* chip = find_chip(bar, QLatin1String(c.key));
        ASSERT_NE(chip, nullptr) << "missing chip: " << c.key;
        EXPECT_TRUE(chip->isVisible()) << c.key << " should be visible";
        EXPECT_TRUE(chip->text().contains(QStringLiteral("●")))
            << c.key << " text: " << chip->text().toStdString();
        EXPECT_TRUE(chip->text().contains(QString::number(c.count)))
            << c.key << " text: " << chip->text().toStdString();
    }
}

// 计数回落 0 后对应徽标重新隐藏（状态栏随任务生命周期收敛）。
TEST(StatusBarChips, ChipHidesAgainWhenCountDropsToZero)
{
    StatusBar bar;
    bar.show();
    bar.set_status_chips(1, 0, 0, 0);
    QLabel* running = find_chip(bar, QLatin1String("running"));
    ASSERT_NE(running, nullptr);
    EXPECT_TRUE(running->isVisible());

    bar.set_status_chips(0, 0, 0, 1);
    QLabel* failed = find_chip(bar, QLatin1String("failed"));
    ASSERT_NE(failed, nullptr);
    EXPECT_TRUE(failed->isVisible());
    EXPECT_FALSE(running->isVisible());
}

TEST(StatusBarChips, EngineButtonRequestsConnectionSettingsAndDotFollowsColor)
{
    StatusBar bar;
    QString page;
    QObject::connect(&bar, &StatusBar::pageRequested,
                     [&page](const QString& key) { page = key; });
    auto* engine = bar.findChild<QPushButton*>("statusAction", Qt::FindDirectChildrenOnly);
    engine = nullptr;
    for (auto* b : bar.findChildren<QPushButton*>("statusAction")) {
        if (b->property("section").toString() == QLatin1String("engine")) engine = b;
    }
    ASSERT_NE(engine, nullptr);
    engine->click();
    EXPECT_EQ(page, QStringLiteral("settings-connection"));

    auto* dot = bar.findChild<QLabel*>("engineStatusDot");
    ASSERT_NE(dot, nullptr);
    bar.set_engine_online(true, QColor("#46a758"));
    EXPECT_EQ(dot->property("engineStatus").toString(), QStringLiteral("online"));
    EXPECT_TRUE(dot->styleSheet().contains(QStringLiteral("#46a758")));
    bar.set_engine_online(false, QColor("#e5484d"));
    EXPECT_EQ(dot->property("engineStatus").toString(), QStringLiteral("offline"));
    EXPECT_TRUE(dot->styleSheet().contains(QStringLiteral("#e5484d")));
}

TEST(StatusBarChips, StatusBarUses28pxFormAndCustomContextMenuActions)
{
    StatusBar bar;
    EXPECT_EQ(bar.minimumHeight(), 28);
    EXPECT_EQ(bar.maximumHeight(), 28);
    EXPECT_EQ(bar.contextMenuPolicy(), Qt::CustomContextMenu);

    auto* menu = bar.build_customize_menu(&bar);
    int checked_actions = 0;
    for (auto* action : menu->actions()) {
        if (action->isCheckable()) ++checked_actions;
    }
    EXPECT_EQ(checked_actions, 7);
    EXPECT_EQ(menu->actions().last()->text(), QStringLiteral("恢复默认显示"));
    delete menu;
}

TEST(StatusBarChips, PrototypeEntriesHaveIcons)
{
    StatusBar bar;
    const QStringList sections = {"down", "up", "seed", "shares", "devices"};
    for (const auto& section : sections) {
        const QPushButton* button = nullptr;
        for (auto* candidate : bar.findChildren<QPushButton*>("statusAction")) {
            if (candidate->property("section").toString() == section) {
                button = candidate;
                break;
            }
        }
        ASSERT_NE(button, nullptr) << qPrintable(section);
        EXPECT_FALSE(button->icon().isNull())
            << "status bar entry " << qPrintable(section) << " must match prototype icon";
    }
}

} // namespace falcon::desktop

// QApplication 级 main（无显示环境回落 offscreen），与 page/theme 测试同口径
int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-statusbar-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
