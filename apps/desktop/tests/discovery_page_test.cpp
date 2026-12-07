/**
 * @file discovery_page_test.cpp
 * @brief 资源发现页搜索区控件形态回归（UI-RD-002 差异 9/10/11）
 *
 * 钉住原型 ui-next discovery 屏的搜索区契约：
 *  - 搜索行与大小过滤行同包在一张 #searchFilterCard 静态卡里；
 *  - 排序与大小单位是 .segmented 分段控件（#viewSegmented /
 *    #viewSegmentButton），不是可见的 QComboBox 下拉；
 *  - 数据仍由隐藏的 QComboBox 承载：排序保留 4 项（相关度/大小/时间/做种，
 *    做种是生产多出的维度，不为对齐原型而丢），单位 2 项（MB/GB）；
 *  - 点分段与程序化改模型双向同步。
 */

#include <gtest/gtest.h>

#include <QApplication>
#include <QComboBox>
#include <QPushButton>
#include <QTemporaryDir>
#include <QWidget>

#include <memory>

#include "pages/discovery_page.hpp"

namespace {

// 页内隐藏的数据模型 QComboBox：按项数区分（排序 4 项 / 大小单位 2 项）。
QComboBox* find_model(QWidget& page, int item_count)
{
    for (QComboBox* combo : page.findChildren<QComboBox*>()) {
        if (combo->count() == item_count) {
            return combo;
        }
    }
    return nullptr;
}

QList<QPushButton*> segment_buttons(QWidget* container)
{
    return container->findChildren<QPushButton*>(QStringLiteral("viewSegmentButton"));
}

} // namespace

namespace falcon::desktop {

class DiscoveryPageTest : public ::testing::Test {
protected:
    void SetUp() override
    {
        page_ = std::make_unique<DiscoveryPage>();
        page_->show();
        QApplication::processEvents();
    }

    void TearDown() override
    {
        page_.reset();
    }

    std::unique_ptr<DiscoveryPage> page_;
};

// 差异 11：两行同卡，且该卡是静态卡（无 summaryCard 的 :hover 提亮占用）。
TEST_F(DiscoveryPageTest, SearchAndFilterShareOneCard)
{
    auto* card = page_->findChild<QWidget*>(QStringLiteral("searchFilterCard"));
    ASSERT_NE(card, nullptr);
    const auto segmented = card->findChildren<QWidget*>(QStringLiteral("viewSegmented"));
    EXPECT_EQ(segmented.size(), 2); // 排序 + 大小单位各一个分段容器
}

// 差异 9：排序是 4 段分段控件，底层模型仍带 currentData() 数据。
TEST_F(DiscoveryPageTest, SortUsesFourSegments)
{
    auto* card = page_->findChild<QWidget*>(QStringLiteral("searchFilterCard"));
    ASSERT_NE(card, nullptr);
    QComboBox* sort_model = find_model(*page_, 4);
    ASSERT_NE(sort_model, nullptr);
    EXPECT_FALSE(sort_model->isVisible()) << "排序模型应隐藏,不应是可见下拉";

    QWidget* sort_segment = nullptr;
    for (QWidget* segment : card->findChildren<QWidget*>(QStringLiteral("viewSegmented"))) {
        const auto buttons = segment_buttons(segment);
        if (buttons.size() == 4) {
            sort_segment = segment;
            EXPECT_EQ(buttons.at(0)->text(), QStringLiteral("相关度"));
            EXPECT_EQ(buttons.at(1)->text(), QStringLiteral("大小"));
            EXPECT_EQ(buttons.at(2)->text(), QStringLiteral("时间"));
            EXPECT_EQ(buttons.at(3)->text(), QStringLiteral("做种"));
            EXPECT_TRUE(buttons.at(0)->isChecked());
        }
    }
    ASSERT_NE(sort_segment, nullptr) << "未找到 4 段排序分段控件";
}

// 差异 10：大小单位是 2 段分段控件（MB/GB）。
TEST_F(DiscoveryPageTest, SizeUnitUsesTwoSegments)
{
    auto* card = page_->findChild<QWidget*>(QStringLiteral("searchFilterCard"));
    ASSERT_NE(card, nullptr);
    QComboBox* unit_model = find_model(*page_, 2);
    ASSERT_NE(unit_model, nullptr);
    EXPECT_FALSE(unit_model->isVisible()) << "单位模型应隐藏,不应是可见下拉";
    EXPECT_EQ(unit_model->currentData().toString(), QStringLiteral("mb"));

    bool found = false;
    for (QWidget* segment : card->findChildren<QWidget*>(QStringLiteral("viewSegmented"))) {
        const auto buttons = segment_buttons(segment);
        if (buttons.size() == 2) {
            found = true;
            EXPECT_EQ(buttons.at(0)->text(), QStringLiteral("MB"));
            EXPECT_EQ(buttons.at(1)->text(), QStringLiteral("GB"));
        }
    }
    EXPECT_TRUE(found) << "未找到 2 段单位分段控件";
}

// 双向同步：点分段 → 模型数据翻转；程序化改模型 → 分段高亮跟随。
TEST_F(DiscoveryPageTest, SegmentAndModelStayInSync)
{
    auto* card = page_->findChild<QWidget*>(QStringLiteral("searchFilterCard"));
    ASSERT_NE(card, nullptr);
    QComboBox* sort_model = find_model(*page_, 4);
    ASSERT_NE(sort_model, nullptr);

    QWidget* sort_segment = nullptr;
    for (QWidget* segment : card->findChildren<QWidget*>(QStringLiteral("viewSegmented"))) {
        if (segment_buttons(segment).size() == 4) {
            sort_segment = segment;
        }
    }
    ASSERT_NE(sort_segment, nullptr);
    const auto buttons = segment_buttons(sort_segment);
    ASSERT_EQ(buttons.size(), 4);

    buttons.at(2)->click(); // 「时间」
    QApplication::processEvents();
    EXPECT_EQ(sort_model->currentData().toString(), QStringLiteral("date"));
    EXPECT_TRUE(buttons.at(2)->isChecked());

    sort_model->setCurrentIndex(1); // 程序化切到「大小」
    QApplication::processEvents();
    EXPECT_TRUE(buttons.at(1)->isChecked());
    EXPECT_FALSE(buttons.at(2)->isChecked());
}

} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // 隔离 engines.json 落盘,避免污染真实 ~/.config。
    QTemporaryDir config_home;
    if (config_home.isValid()) {
        qputenv("XDG_CONFIG_HOME", config_home.path().toUtf8());
    }
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-discovery-page-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}