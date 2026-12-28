/**
 * @file discovery_page_test.cpp
 * @brief 资源发现页搜索区与引擎折叠区控件形态回归（UI-RD-002 差异 9/10/11/13）
 *
 * 钉住原型 ui-next 发现屏的搜索区契约：
 *  - 搜索行与大小过滤行同包在一张卡里；
 *  - 排序与大小单位是 .segmented 分段控件（#viewSegmented /
 *    #viewSegmentButton），不是可见的 QComboBox 下拉；
 *  - 数据仍由隐藏的 QComboBox 承载：排序保留 4 项（相关度/大小/时间/做种，
 *    做种是生产多出的排序维度，不为对齐原型而丢），单位 2 项（MB/GB）；
 *  - 点分段与程序化改模型双向同步；
 *  - 已启用资源站默认折叠（摘要行 + 展开区真隐藏），展开后每个启用引擎一张卡。
 */

#include <gtest/gtest.h>

#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QFile>
#include <QFrame>
#include <QHeaderView>
#include <QLabel>
#include <QLayout>
#include <QPushButton>
#include <QSettings>
#include <QTabWidget>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QThread>
#include <QWidget>

#include <memory>

#include "pages/discovery_page.hpp"
#include "services/search_engine_catalog.hpp"
#include "services/search_service.hpp"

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

/// 在临时 XDG_CONFIG_HOME 下写一份 engines.json：2 启用 + 1 停用。
void write_engines_json(const QTemporaryDir& config_home)
{
    const QString dir = config_home.path() + QStringLiteral("/falcon");
    QDir().mkpath(dir);
    QFile file(dir + QStringLiteral("/engines.json"));
    if (!file.open(QIODevice::WriteOnly | QIODevice::Text)) {
        qFatal("cannot write engines.json fixture");
    }
    file.write(R"json({
      "search_engines": [
        {"name": "Alpha", "base_url": "https://alpha.example",
         "search_path": "/s", "response_format": "json", "enabled": true,
         "delay_ms": 1200, "weight": 1.0,
         "params": {}, "selectors": {}, "headers": {}},
        {"name": "BetaSite", "base_url": "https://beta.example",
         "search_path": "/s", "response_format": "json", "enabled": true,
         "delay_ms": 2500, "weight": 0.8,
         "params": {}, "selectors": {}, "headers": {}},
        {"name": "Gamma", "base_url": "https://gamma.example",
         "search_path": "/s", "response_format": "html", "enabled": false,
         "delay_ms": 2000, "weight": 1.0,
         "params": {}, "selectors": {}, "headers": {}}
      ]
    })json");
    file.close();
}

void write_sniff_history()
{
    QVariantList rows;
    QVariantMap first;
    first.insert(QStringLiteral("url"), QStringLiteral("https://alpha.example/clip.mp4"));
    first.insert(QStringLiteral("filename"), QStringLiteral("clip.mp4"));
    first.insert(QStringLiteral("source"), QStringLiteral("alpha.example"));
    first.insert(QStringLiteral("size"), 2048);
    first.insert(QStringLiteral("time"), QStringLiteral("2026-12-20T10:00:00"));
    rows.append(first);

    QVariantMap second;
    second.insert(QStringLiteral("url"), QStringLiteral("https://beta.example/doc.pdf"));
    second.insert(QStringLiteral("filename"), QStringLiteral("doc.pdf"));
    second.insert(QStringLiteral("source"), QStringLiteral("beta.example"));
    second.insert(QStringLiteral("size"), 4096);
    second.insert(QStringLiteral("time"), QStringLiteral("2026-12-20T10:01:00"));
    rows.append(second);

    QSettings settings;
    settings.setValue(QStringLiteral("desktop/sniff_resources"), rows);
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

// 差异 13：摘要行是按钮（不是勾选框），默认折叠时展开区真隐藏——
// 旧实现 checkable QGroupBox 的 unchecked 只禁用子控件不隐藏内容。
TEST_F(DiscoveryPageTest, EnginesSectionCollapsedByDefault)
{
    auto* summary = page_->findChild<QPushButton*>(QStringLiteral("engineSummary"));
    ASSERT_NE(summary, nullptr) << "摘要行应为 QPushButton";
    EXPECT_TRUE(summary->isCheckable()) << "摘要行应可点切换折叠";

    auto* section = page_->findChild<QWidget*>(QStringLiteral("engineSection"));
    ASSERT_NE(section, nullptr);
    auto* detail = section->findChild<QWidget*>(QStringLiteral("engineDetail"));
    ASSERT_NE(detail, nullptr);
    EXPECT_FALSE(detail->isVisible()) << "展开区在默认折叠下应隐藏";
}

// 差异 13：点摘要行展开后展开区可见，且每个启用引擎渲染一张卡。
TEST_F(DiscoveryPageTest, EnginesExpandShowsOneCardPerEnabledEngine)
{
    auto* summary = page_->findChild<QPushButton*>(QStringLiteral("engineSummary"));
    ASSERT_NE(summary, nullptr);
    summary->click();
    QApplication::processEvents();

    auto* section = page_->findChild<QWidget*>(QStringLiteral("engineSection"));
    auto* detail = section->findChild<QWidget*>(QStringLiteral("engineDetail"));
    ASSERT_NE(detail, nullptr);
    EXPECT_TRUE(detail->isVisible()) << "展开后展开区应可见";

    const auto cards = section->findChildren<QWidget*>(QStringLiteral("engineCard"));
    ASSERT_EQ(cards.size(), 2) << "只渲染启用引擎（2 个），停用的 Gamma 不出现在卡上";

    // 摘要行副标题显示启用数
    auto* subtitle = section->findChild<QLabel*>(QStringLiteral("engineSummarySubtitle"));
    ASSERT_NE(subtitle, nullptr);
    EXPECT_EQ(subtitle->text(), QStringLiteral("2 个站点 · 搜索时并发请求"));

    // 卡片内容：名称与域名落位
    const QString joined = [&]() {
        QString all;
        for (QWidget* card : cards) {
            if (const auto* name = card->findChild<QLabel*>(QStringLiteral("engineCardName"))) {
                all += name->text();
            }
            if (const auto* url = card->findChild<QLabel*>(QStringLiteral("engineCardUrl"))) {
                all += url->text();
            }
            if (const auto* tag = card->findChild<QLabel*>(QStringLiteral("engineCardTag"))) {
                all += tag->text();
            }
            if (const auto* delay = card->findChild<QLabel*>(QStringLiteral("engineCardDelay"))) {
                all += delay->text();
            }
        }
        return all;
    }();
    EXPECT_TRUE(joined.contains(QStringLiteral("Alpha")));
    EXPECT_TRUE(joined.contains(QStringLiteral("https://alpha.example")));
    EXPECT_TRUE(joined.contains(QStringLiteral("BetaSite")));
    EXPECT_TRUE(joined.contains(QStringLiteral("https://beta.example")));
    EXPECT_FALSE(joined.contains(QStringLiteral("Gamma"))) << "停用的引擎不应出现在卡上";
    EXPECT_TRUE(joined.contains(QStringLiteral("已启用")));
    EXPECT_TRUE(joined.contains(QStringLiteral("请求间隔 1200ms")));
    EXPECT_TRUE(joined.contains(QStringLiteral("请求间隔 2500ms")));
    EXPECT_FALSE(joined.contains(QStringLiteral("延迟")));

    // weight fixed to 1 decimal place (UIP-009: matches prototype 1.0; Alpha=1.0 / BetaSite=0.8)
    QStringList weights;
    for (QWidget* card : cards) {
        if (const auto* w = card->findChild<QLabel*>(QStringLiteral("engineCardWeight"))) {
            weights << w->text();
        }
    }
    EXPECT_TRUE(weights.contains(QStringLiteral("权重 1.0")));
    EXPECT_TRUE(weights.contains(QStringLiteral("权重 0.8")));
    EXPECT_FALSE(weights.contains(QStringLiteral("权重 1.00")));
}

TEST_F(DiscoveryPageTest, EngineCardBadgesUseCenteredSquareMark)
{
    auto* summary = page_->findChild<QPushButton*>(QStringLiteral("engineSummary"));
    ASSERT_NE(summary, nullptr);
    summary->click();
    QApplication::processEvents();

    const auto badges = page_->findChildren<QLabel*>(QStringLiteral("engineCardBadge"));
    ASSERT_FALSE(badges.isEmpty());
    for (const QLabel* badge : badges) {
        EXPECT_EQ(badge->size(), QSize(34, 34));
        EXPECT_EQ(badge->alignment(), Qt::AlignCenter);
    }
}

TEST_F(DiscoveryPageTest, EngineSummaryGlobeIsCenteredInItsPlate)
{
    auto* plate = page_->findChild<QFrame*>(QStringLiteral("engineSummaryIco"));
    ASSERT_NE(plate, nullptr);
    ASSERT_NE(plate->layout(), nullptr);
    ASSERT_NE(plate->layout()->itemAt(0), nullptr);
    EXPECT_EQ(plate->layout()->itemAt(0)->alignment(), Qt::AlignCenter);
}

// 差异 13：展开后引擎卡不得被下方结果表挤扁——卡片内容三行（名称/元信息/
// 底部操作），高度至少有可读阈值。结果表是 Expanding，此前会把展开区压到
// 最小高度，卡片互相重叠。
TEST_F(DiscoveryPageTest, ExpandedEngineCardsAreNotSqueezed)
{
    page_->resize(1120, 720);
    QApplication::processEvents();

    auto* summary = page_->findChild<QPushButton*>(QStringLiteral("engineSummary"));
    ASSERT_NE(summary, nullptr);
    summary->click();
    QApplication::processEvents();
    QApplication::processEvents();

    auto* section = page_->findChild<QWidget*>(QStringLiteral("engineSection"));
    ASSERT_NE(section, nullptr);
    const auto cards = section->findChildren<QWidget*>(QStringLiteral("engineCard"));
    ASSERT_EQ(cards.size(), 2);
    for (QWidget* card : cards) {
        EXPECT_GE(card->height(), 90) << "引擎卡被挤扁(卡片内容重叠)";
        EXPECT_LE(card->height(), 160);
    }
}

// 差异 62：结果表与下载/回收站同款 #taskTable 卡面。原型每张表都包在
// .table-wrap（白卡 + 描边 + 11px 圆角）里，无 objectName 时 QTableWidget
// 走通用规则=透明无描边，结果表裸贴在页面底色上。
TEST_F(DiscoveryPageTest, ResultsTableUsesTaskTableCardSurface)
{
    const auto tables = page_->findChildren<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_EQ(tables.size(), 1) << "结果表应挂 #taskTable 卡面,与下载/回收站同款";

    auto* table = tables.first();
    EXPECT_EQ(table->columnCount(), 7) << "原型 7 列:标题/大小/来源/类型/做种/下载/操作";

    QAbstractItemModel* header_model = table->horizontalHeader()->model();
    ASSERT_NE(header_model, nullptr);
    const auto header_text = [&](int col) {
        return header_model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
    };
    EXPECT_EQ(header_text(0), QStringLiteral("标题"));
    EXPECT_EQ(header_text(1), QStringLiteral("大小"));
    EXPECT_EQ(header_text(2), QStringLiteral("来源"));
    EXPECT_EQ(header_text(3), QStringLiteral("类型"));
    EXPECT_EQ(header_text(4), QStringLiteral("做种"));
    EXPECT_EQ(header_text(5), QStringLiteral("下载"));
    // 差异 66 同族：操作列恒在末列，中间列 做种(4)/下载(5) 不越位
    EXPECT_EQ(header_text(6), QStringLiteral("操作"));
    EXPECT_TRUE(table->horizontalHeader()->isVisible())
        << "原型 .tbl th 有 card_hover 表头带,不能隐藏表头";
}

// 差异 66 同族：结果行按共享列下标落格——做种/下载行落在「做种/下载」列，
// 操作钮在末列；列序常量与表头一致（改常量即改整表）。
TEST_F(DiscoveryPageTest, ResultRowFollowsHeaderColumnOrder)
{
    SearchResultItem item;
    item.title = QStringLiteral("ubuntu-24.04.iso");
    item.url = QStringLiteral("magnet:?xt=urn:btih:abc");
    item.size = QStringLiteral("5.7 GB");
    item.source = QStringLiteral("Ubuntu 官方");
    item.type = QStringLiteral("BT");
    item.seeders = 1204;
    item.leechers = 3891;
    // Second row without swarm counts: the prototype prints an em dash.
    SearchResultItem bare;
    bare.title = QStringLiteral("no-swarm.zip");
    bare.url = QStringLiteral("https://example.com/a.zip");
    bare.size = QStringLiteral("1.0 MB");
    bare.source = QStringLiteral("example");
    bare.type = QStringLiteral("HTTP");
    page_->display_results({item, bare});

    auto* table = page_->findChild<QTableWidget*>(QStringLiteral("taskTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 2);
    ASSERT_EQ(table->columnCount(), DiscoveryPage::kResultColumnCount);
    const auto text = [&](int row, int col) {
        const auto* cell = table->item(row, col);
        return cell != nullptr ? cell->text() : QString();
    };
    EXPECT_EQ(text(0, DiscoveryPage::kResultTitleColumn), item.title);
    EXPECT_EQ(text(0, DiscoveryPage::kResultSizeColumn), item.size);
    EXPECT_EQ(text(0, DiscoveryPage::kResultSourceColumn), item.source);
    EXPECT_EQ(text(0, DiscoveryPage::kResultTypeColumn), item.type);
    // Counts keep grouping separators, not the old 1.2K abbreviation.
    EXPECT_EQ(text(0, DiscoveryPage::kResultSeedersColumn), QStringLiteral("1,204"));
    EXPECT_EQ(text(0, DiscoveryPage::kResultLeechersColumn), QStringLiteral("3,891"));
    // Missing swarm counts read as an em dash, not a hyphen.
    EXPECT_EQ(text(1, DiscoveryPage::kResultSeedersColumn), QStringLiteral("—"));
    EXPECT_EQ(text(1, DiscoveryPage::kResultLeechersColumn), QStringLiteral("—"));

    // One inline small primary action; copying lives in the row context menu.
    auto* action_cell = table->cellWidget(0, DiscoveryPage::kResultActionColumn);
    ASSERT_NE(action_cell, nullptr) << "操作钮必须在末列";
    const auto action_buttons = action_cell->findChildren<QPushButton*>();
    ASSERT_EQ(action_buttons.size(), 1) << "操作列只留一枚小号主钮";
    EXPECT_EQ(action_buttons.first()->text(), QStringLiteral("搜资源站"));
    EXPECT_EQ(action_buttons.first()->property("btnSm").toBool(), true);
    EXPECT_EQ(action_buttons.first()->objectName(), QStringLiteral("primaryButton"));
    EXPECT_EQ(table->columnWidth(DiscoveryPage::kResultActionColumn), 100);

    // 表头与常量一一对应
    QAbstractItemModel* header_model = table->horizontalHeader()->model();
    ASSERT_NE(header_model, nullptr);
    const auto header = [&](int col) {
        return header_model->headerData(col, Qt::Horizontal, Qt::DisplayRole).toString();
    };
    EXPECT_EQ(header(DiscoveryPage::kResultSeedersColumn), QStringLiteral("做种"));
    EXPECT_EQ(header(DiscoveryPage::kResultLeechersColumn), QStringLiteral("下载"));
    EXPECT_EQ(header(DiscoveryPage::kResultActionColumn), QStringLiteral("操作"));
}

// 差异 13：再点一次摘要行收起——展开区隐藏，回到默认折叠态。
TEST_F(DiscoveryPageTest, EnginesSectionRecollapses)
{
    auto* summary = page_->findChild<QPushButton*>(QStringLiteral("engineSummary"));
    ASSERT_NE(summary, nullptr);
    summary->click();
    QApplication::processEvents();
    summary->click();
    QApplication::processEvents();

    auto* section = page_->findChild<QWidget*>(QStringLiteral("engineSection"));
    auto* detail = section->findChild<QWidget*>(QStringLiteral("engineDetail"));
    ASSERT_NE(detail, nullptr);
    EXPECT_FALSE(detail->isVisible()) << "再次点击应收起展开区";
}

TEST_F(DiscoveryPageTest, SearchCancellationDropsWorkerResult)
{
    SearchEngineCatalog catalog;
    ASSERT_TRUE(catalog.load());
    for (const auto& engine : catalog.engines()) {
        if (engine.enabled) {
            ASSERT_TRUE(catalog.set_enabled(engine.name, false));
        }
    }

    SearchService service;
    bool error_emitted = false;
    QObject::connect(&service, &SearchService::search_error, &service,
                     [&error_emitted](const QString&, const QString&) {
                         error_emitted = true;
                     });
    service.search(QStringLiteral("cancel me"));
    service.cancel_search();
    QThread::msleep(30);
    QApplication::processEvents();
    EXPECT_FALSE(error_emitted);
}

TEST_F(DiscoveryPageTest, DestroyingSearchServiceDropsLateWorkerResult)
{
    SearchEngineCatalog catalog;
    ASSERT_TRUE(catalog.load());
    for (const auto& engine : catalog.engines()) {
        if (engine.enabled) {
            ASSERT_TRUE(catalog.set_enabled(engine.name, false));
        }
    }

    bool callback_called = false;
    bool error_emitted = false;
    auto service = std::make_unique<SearchService>();
    QObject::connect(service.get(), &SearchService::search_error, service.get(),
                     [&error_emitted](const QString&, const QString&) {
                         error_emitted = true;
                     });
    service->search(QStringLiteral("destroy me"), {},
                    [&callback_called](const QList<SearchResultItem>&) {
                        callback_called = true;
                    });
    service.reset();
    QThread::msleep(30);
    QApplication::processEvents();
    EXPECT_FALSE(callback_called);
    EXPECT_FALSE(error_emitted);
}

TEST_F(DiscoveryPageTest, SniffResourcesHaveIndependentPageWithFilters)
{
    write_sniff_history();
    SniffResourcesPage sniff;
    sniff.show();
    QApplication::processEvents();

    EXPECT_EQ(page_->findChild<QTabWidget*>(QStringLiteral("discoveryTabs")), nullptr);
    EXPECT_EQ(page_->findChild<QTableWidget*>(QStringLiteral("sniffTable")), nullptr);
    EXPECT_EQ(sniff.property("route").toString(), QStringLiteral("sniff"));

    auto* table = sniff.findChild<QTableWidget*>(QStringLiteral("sniffTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 2);

    auto* source = sniff.findChild<QLineEdit*>(QStringLiteral("sniffSourceFilter"));
    auto* type = sniff.findChild<QComboBox*>(QStringLiteral("sniffTypeFilter"));
    auto* min_size = sniff.findChild<QLineEdit*>(QStringLiteral("sniffMinSize"));
    ASSERT_NE(source, nullptr);
    ASSERT_NE(type, nullptr);
    ASSERT_NE(min_size, nullptr);

    source->setText(QStringLiteral("alpha"));
    QApplication::processEvents();
    ASSERT_EQ(table->rowCount(), 1);
    EXPECT_EQ(table->item(0, 0)->text(), QStringLiteral("clip.mp4"));

    source->clear();
    type->setCurrentText(QStringLiteral("文档"));
    QApplication::processEvents();
    ASSERT_EQ(table->rowCount(), 1);
    EXPECT_EQ(table->item(0, 0)->text(), QStringLiteral("doc.pdf"));

    type->setCurrentIndex(0);
    min_size->setText(QStringLiteral("999999"));
    QApplication::processEvents();
    EXPECT_EQ(table->rowCount(), 0);
}

TEST_F(DiscoveryPageTest, SniffResourcesRetryAndRemoveSelectedRows)
{
    write_sniff_history();
    SniffResourcesPage sniff;
    sniff.show();
    QApplication::processEvents();

    auto* table = sniff.findChild<QTableWidget*>(QStringLiteral("sniffTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 2);
    table->selectRow(0);
    QApplication::processEvents();

    QString retried;
    bool started_immediately = false;
    QObject::connect(&sniff, &SniffResourcesPage::direct_download_requested,
                     &sniff,
                     [&](const QString& url, bool start) {
                         retried = url;
                         started_immediately = start;
                     });

    auto* retry = sniff.findChild<QPushButton*>(QStringLiteral("sniffRetryButton"));
    ASSERT_NE(retry, nullptr);
    retry->click();
    QApplication::processEvents();
    EXPECT_EQ(retried, QStringLiteral("https://alpha.example/clip.mp4"));
    EXPECT_TRUE(started_immediately);

    auto* remove = sniff.findChild<QPushButton*>(QStringLiteral("sniffRemoveButton"));
    ASSERT_NE(remove, nullptr);
    remove->click();
    QApplication::processEvents();
    EXPECT_EQ(QSettings().value(QStringLiteral("desktop/sniff_resources")).toList().size(), 1);
    ASSERT_EQ(table->rowCount(), 1);
    EXPECT_EQ(table->item(0, 0)->text(), QStringLiteral("doc.pdf"));
}

TEST_F(DiscoveryPageTest, SniffResourcesClearHistoryRemovesAllRows)
{
    write_sniff_history();
    SniffResourcesPage sniff;
    sniff.show();
    QApplication::processEvents();

    auto* table = sniff.findChild<QTableWidget*>(QStringLiteral("sniffTable"));
    ASSERT_NE(table, nullptr);
    ASSERT_EQ(table->rowCount(), 2);

    auto* clear = sniff.findChild<QPushButton*>(QStringLiteral("sniffClearButton"));
    ASSERT_NE(clear, nullptr);
    clear->click();
    QApplication::processEvents();
    EXPECT_FALSE(QSettings().contains(QStringLiteral("desktop/sniff_resources")));
    EXPECT_EQ(table->rowCount(), 0);
}

// UIP-023：资源站设置卡改名后，发现页空态指引应指向「资源站」页签
TEST_F(DiscoveryPageTest, EnginesEmptyStatePointsAtSettingsResourceTab)
{
    const QString path = QString::fromStdString(
        falcon::desktop::SearchEngineCatalog::default_path());
    QFile original_file(path);
    ASSERT_TRUE(original_file.open(QIODevice::ReadOnly));
    const QByteArray original = original_file.readAll();
    original_file.close();

    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    file.write(R"json({"search_engines": [
      {"name": "Alpha", "base_url": "https://alpha.example", "search_path": "/s",
       "response_format": "json", "enabled": false, "delay_ms": 1200, "weight": 1.0,
       "params": {}, "selectors": {}, "headers": {}}]})json");
    file.close();

    {
        falcon::desktop::DiscoveryPage page;
        page.show();
        QApplication::processEvents();
        auto* summary = page.findChild<QPushButton*>(QStringLiteral("engineSummary"));
        ASSERT_NE(summary, nullptr);
        summary->click();
        QApplication::processEvents();
        auto* empty = page.findChild<QLabel*>(QStringLiteral("engineEmptyState"));
        ASSERT_NE(empty, nullptr);
        EXPECT_TRUE(empty->isVisible());
        EXPECT_TRUE(empty->text().contains(QStringLiteral("「资源站」页签")))
            << empty->text().toStdString();
    }

    // Restore the shared fixture so later tests still see two enabled engines.
    QFile restore(path);
    ASSERT_TRUE(restore.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text));
    restore.write(original);
    restore.close();
}

} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    // 隔离 engines.json 落盘,避免污染真实 ~/.config
    QTemporaryDir config_home;
    if (config_home.isValid()) {
        qputenv("XDG_CONFIG_HOME", config_home.path().toUtf8());
        write_engines_json(config_home);
    }
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-discovery-page-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
