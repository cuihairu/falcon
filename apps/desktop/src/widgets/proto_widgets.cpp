#include "widgets/ui_components.hpp"
/**
 * @file proto_widgets.cpp
 * @brief ui-next 原型通用组件实现
 */

#include "proto_widgets.hpp"

#include "utils/icon_utils.hpp"
#include "utils/elevation.hpp"

#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QHeaderView>
#include <QAbstractItemView>
#include <QButtonGroup>
#include <QComboBox>
#include <QFrame>
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QSizePolicy>
#include <QFont>
#include <QEvent>
#include <QPointer>

namespace falcon::desktop::proto {
namespace {

/** 画布白色卡片：QFrame + StyledBackground，用 QSS 已有卡片视觉 */
QFrame* card_frame(QWidget* parent)
{
    auto* frame = new QFrame(parent);
    frame->setObjectName("summaryCard");
    frame->setFrameShape(QFrame::StyledPanel);
    frame->setAttribute(Qt::WA_StyledBackground, true);
    elevation::apply(frame, elevation::Level::Card);
    return frame;
}

} // namespace

QWidget* page_header(const QString& title, const QString& subtitle, QWidget* parent)
{
    auto* hero = new QWidget(parent);
    hero->setObjectName("downloadHero");
    elevation::apply(hero, elevation::Level::Raised);
    auto* layout = new QVBoxLayout(hero);
    layout->setContentsMargins(20, 18, 20, 18);
    layout->setSpacing(4);

    auto* title_label = new QLabel(title, hero);
    title_label->setObjectName("heroTitle");
    layout->addWidget(title_label);

    auto* subtitle_label = new QLabel(subtitle, hero);
    subtitle_label->setObjectName("heroDescription");
    subtitle_label->setWordWrap(true);
    layout->addWidget(subtitle_label);
    return hero;
}

QWidget* notice(const QString& text, QWidget* parent, bool accent)
{
    auto* bar = new QWidget(parent);
    bar->setObjectName("summaryCard");
    bar->setAttribute(Qt::WA_StyledBackground, true);
    elevation::apply(bar, elevation::Level::Card);
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(14, 10, 14, 10);
    layout->setSpacing(10);

    auto* icon = new QLabel(accent ? QStringLiteral("●") : QStringLiteral("i"), bar);
    QFont f = icon->font();
    f.setBold(true);
    icon->setFont(f);
    icon->setFixedWidth(16);
    icon->setObjectName(accent ? "summaryValue" : "sectionLabel");
    layout->addWidget(icon, 0, Qt::AlignTop);

    auto* body = new QLabel(text, bar);
    body->setWordWrap(true);
    body->setObjectName("sectionLabel");
    layout->addWidget(body, 1);
    return bar;
}

QWidget* section_card(const QString& title, QWidget* parent, int margin)
{
    auto* card = card_frame(parent);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(margin, margin, margin, margin);
    layout->setSpacing(10);

    if (!title.isEmpty()) {
        // 差异 33:节头走 #sectionTitle(原型 .section-card h3 14px/700
        // 正文色);旧 #sectionLabel(11px/600 灰)比自身 12px 副行还小
        auto* title_label = new QLabel(title, card);
        title_label->setObjectName("sectionTitle");
        layout->addWidget(title_label);
    }
    return card;
}

QWidget* stat_card(const QString& value, const QString& caption, QWidget* parent)
{
    auto* card = card_frame(parent);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(16, 14, 16, 14);
    layout->setSpacing(4);
    layout->setAlignment(Qt::AlignCenter);

    auto* value_label = new QLabel(value, card);
    // display-tier number (UI-ELEVATION-001); summaryValue stays reserved
    // for legacy glyph labels (notice/action-card icons)
    value_label->setObjectName("statValue");
    layout->addWidget(value_label, 0, Qt::AlignCenter);

    auto* caption_label = new QLabel(caption, card);
    caption_label->setObjectName("summaryCaption");
    layout->addWidget(caption_label, 0, Qt::AlignCenter);
    return card;
}

namespace {

/**
 * @brief 依内部 layout 实高给 QPushButton 兜 minimumHeight。
 *
 * QPushButton::sizeHint()/minimumSizeHint() 走样式(CT_PushButton)，
 * 只按按钮自身文本(空)估高，完全不看挂在按钮上的内部 layout；而
 * QSS 的字号在 polish(展示)时才落到子件 label 上——构造期取到的
 * layout 期望高是按未 polish 字体算的偏小值。三处事件(Show/
 * LayoutRequest/StyleChange)覆盖：首次展示、子件 sizeHint 失效
 * (字号落地)、主题切换重刷 QSS。
 */
class CardButtonContentSizer : public QObject
{
public:
    explicit CardButtonContentSizer(QPushButton* button)
        : QObject(button), m_button(button)
    {
        button->installEventFilter(this);
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (watched == m_button
            && (event->type() == QEvent::Show
                || event->type() == QEvent::LayoutRequest
                || event->type() == QEvent::StyleChange)) {
            const QLayout* layout = m_button->layout();
            if (layout) {
                const int needed = layout->sizeHint().height();
                if (needed > m_button->minimumHeight()) {
                    m_button->setMinimumHeight(needed);
                }
            }
        }
        return QObject::eventFilter(watched, event);
    }

private:
    QPointer<QPushButton> m_button;
};

} // namespace

QWidget* action_card(icons::Id icon, const QString& title,
                     const QString& subtitle, QWidget* parent,
                     QObject* receiver, const char* member)
{
    auto* button = new QPushButton(parent);
    button->setObjectName("navTab");
    button->setCursor(Qt::PointingHandCursor);
    button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Minimum);

    auto* layout = new QHBoxLayout(button);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(12);

    // 原型 .a-ico：40×40 accent-soft 圆角盘 + accent 色图标（位图在
    // 内层标签，主题切换随页面 refresh() 重建，与 node_card 同法）
    auto* icon_box = new QLabel(button);
    icon_box->setObjectName("aIconBox");
    icon_box->setAttribute(Qt::WA_StyledBackground, true);
    icon_box->setFixedSize(40, 40);
    icon_box->setAlignment(Qt::AlignCenter);
    auto* icon_glyph = new QLabel(icon_box);
    icon_glyph->setPixmap(icons::themed(icon, icons::ColorRole::Accent)
                              .pixmap(QSize(20, 20)));
    icon_glyph->setFixedSize(20, 20);
    icon_glyph->setAlignment(Qt::AlignCenter);
    {
        auto* icon_layout = new QHBoxLayout(icon_box);
        icon_layout->setContentsMargins(0, 0, 0, 0);
        icon_layout->addWidget(icon_glyph);
    }
    layout->addWidget(icon_box);

    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* title_label = new QLabel(title, button);
    // 差异 33:卡片内标题按原型 .airdrop-card .a-txt b(13px 正文色)
    title_label->setObjectName("rowLabel");
    QFont f = title_label->font();
    f.setBold(true);
    title_label->setFont(f);
    text->addWidget(title_label);
    auto* sub_label = new QLabel(subtitle, button);
    sub_label->setObjectName("summaryCaption");
    sub_label->setWordWrap(true);
    text->addWidget(sub_label);
    layout->addLayout(text, 1);

    // 原型 .a-arrow：16px 尾端箭头，--text-disabled 灰
    auto* arrow = new QLabel(button);
    arrow->setObjectName("aArrow");
    arrow->setPixmap(icons::themed(icons::Id::ChevronRight,
                                   icons::ColorRole::TextDisabled)
                         .pixmap(QSize(16, 16)));
    arrow->setFixedSize(16, 16);
    arrow->setAlignment(Qt::AlignCenter);
    layout->addWidget(arrow);

    new CardButtonContentSizer(button);

    if (receiver && member) {
        QObject::connect(button, SIGNAL(clicked()), receiver, member);
    }
    return button;
}

QWidget* flow_steps(const QStringList& steps, QWidget* parent)
{
    auto* bar = new QWidget(parent);
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 4, 0, 4);
    layout->setSpacing(8);

    for (int i = 0; i < steps.size(); ++i) {
        if (i > 0) {
            auto* arrow = new QLabel(QStringLiteral("→"), bar);
            arrow->setObjectName("summaryCaption");
            layout->addWidget(arrow, 0, Qt::AlignCenter);
        }
        // 原型 .flow .step 是描边小芯片；「1 在 A 设备…」这类前导序号
        // 步（NAS 页）序号走 accent 粗体（原型 <b>1</b>）
        auto* chip = new QWidget(bar);
        chip->setObjectName("flowStep");
        chip->setAttribute(Qt::WA_StyledBackground, true);
        auto* chip_layout = new QHBoxLayout(chip);
        chip_layout->setContentsMargins(11, 8, 11, 8);
        chip_layout->setSpacing(4);
        const QString text = steps.at(i);
        const int split = text.indexOf(QLatin1Char(' '));
        if (split > 0 && text.left(split).toInt() > 0) {
            auto* num = new QLabel(text.left(split), chip);
            num->setObjectName("flowStepNum");
            chip_layout->addWidget(num);
            auto* rest = new QLabel(text.mid(split + 1), chip);
            rest->setObjectName("flowStepText");
            rest->setWordWrap(true);
            chip_layout->addWidget(rest, 1);
        } else {
            auto* label = new QLabel(text, chip);
            label->setObjectName("flowStepText");
            label->setWordWrap(true);
            chip_layout->addWidget(label, 1);
        }
        layout->addWidget(chip, 1);
    }
    return bar;
}

QWidget* flow_steps_titled(const QStringList& titles, const QStringList& bodies,
                           const QStringList& subs, QWidget* parent)
{
    auto* bar = new QWidget(parent);
    auto* layout = new QHBoxLayout(bar);
    layout->setContentsMargins(0, 4, 0, 4);
    layout->setSpacing(8);

    for (int i = 0; i < titles.size(); ++i) {
        if (i > 0) {
            auto* arrow = new QLabel(QStringLiteral("→"), bar);
            arrow->setObjectName("summaryCaption");
            layout->addWidget(arrow, 0, Qt::AlignCenter);
        }
        // 原型三段内容步：<b>阶段 N</b> + <div>正文<br><span class="muted tiny">副行</span></div>
        auto* chip = new QWidget(bar);
        chip->setObjectName("flowStep");
        chip->setAttribute(Qt::WA_StyledBackground, true);
        auto* chip_layout = new QVBoxLayout(chip);
        chip_layout->setContentsMargins(11, 8, 11, 8);
        chip_layout->setSpacing(2);
        auto* title = new QLabel(titles.at(i), chip);
        title->setObjectName("flowStepNum");
        chip_layout->addWidget(title);
        if (i < bodies.size() && !bodies.at(i).isEmpty()) {
            auto* body = new QLabel(bodies.at(i), chip);
            body->setObjectName("flowStepText");
            body->setWordWrap(true);
            chip_layout->addWidget(body);
        }
        if (i < subs.size() && !subs.at(i).isEmpty()) {
            auto* sub = new QLabel(subs.at(i), chip);
            sub->setObjectName("summaryCaption");
            sub->setWordWrap(true);
            chip_layout->addWidget(sub);
        }
        layout->addWidget(chip, 1);
    }
    return bar;
}

QString wrap_long_value(const QString& text, int max_chars)
{
    if (max_chars < 16 || text.size() <= max_chars) return text;
    QString out;
    out.reserve(text.size() + text.size() / max_chars);
    int line_len = 0;
    for (int i = 0; i < text.size(); ++i) {
        const QChar ch = text.at(i);
        out.append(ch);
        ++line_len;
        const bool delimiter = ch == QLatin1Char('/') || ch == QLatin1Char('\\')
                            || ch == QLatin1Char('?') || ch == QLatin1Char('&')
                            || ch == QLatin1Char('=') || ch == QLatin1Char(':');
        if ((delimiter && line_len >= max_chars / 2) || line_len >= max_chars) {
            if (i + 1 < text.size() && text.at(i + 1) != QLatin1Char('\n')) {
                out.append(QLatin1Char('\n'));
            }
            line_len = 0;
        }
    }
    return out;
}

QWidget* info_cell(const QString& label, const QString& value, QWidget* parent)
{
    auto* cell = new QWidget(parent);
    auto* layout = new QVBoxLayout(cell);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);

    auto* label_widget = new QLabel(label, cell);
    label_widget->setObjectName("summaryCaption");
    layout->addWidget(label_widget);

    auto* value_widget = new QLabel(wrap_long_value(value), cell);
    // 值行 = {{text}} 正文色（原型 .detail-grid b 默认继承 --text，
    // 12.5px/600）；此前误挂 #sectionLabel（组标题灰），与原型不符
    value_widget->setObjectName("infoValue");
    value_widget->setWordWrap(true);
    value_widget->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(value_widget);
    return cell;
}

QWidget* node_card(icons::Id icon, const QString& name,
                   const QString& subtitle, const QString& status, bool status_ok,
                   const QStringList& capabilities, const QString& footer,
                   QWidget* parent, QWidget* actions_row)
{
    auto* card = card_frame(parent);
    auto* layout = new QVBoxLayout(card);
    layout->setContentsMargins(14, 12, 14, 12);
    layout->setSpacing(8);

    auto* top = new QHBoxLayout();
    top->setSpacing(10);
    // 原型 .n-ico：34×34 accent-soft 圆角底 + accent 色图标
    auto* icon_box = new QLabel(card);
    icon_box->setObjectName("nodeIconBox");
    icon_box->setAttribute(Qt::WA_StyledBackground, true);
    icon_box->setFixedSize(34, 34);
    icon_box->setAlignment(Qt::AlignCenter);
    auto* icon_glyph = new QLabel(icon_box);
    icon_glyph->setPixmap(icons::themed(icon, icons::ColorRole::Accent)
                              .pixmap(QSize(18, 18)));
    icon_glyph->setFixedSize(18, 18);
    icon_glyph->setAlignment(Qt::AlignCenter);
    {
        auto* icon_layout = new QHBoxLayout(icon_box);
        icon_layout->setContentsMargins(0, 0, 0, 0);
        icon_layout->addWidget(icon_glyph);
    }
    top->addWidget(icon_box);

    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* name_label = new QLabel(name, card);
    // 差异 33:节点卡名称按原型 .g-head b/.f-info b(13px 正文色)
    name_label->setObjectName("rowLabel");
    QFont f = name_label->font();
    f.setBold(true);
    name_label->setFont(f);
    text->addWidget(name_label);
    auto* sub_label = new QLabel(subtitle, card);
    sub_label->setObjectName("summaryCaption");
    text->addWidget(sub_label);
    top->addLayout(text, 1);

    if (!status.isEmpty()) {
        // 原型 .tag.ok / .tag.warn 软底徽标（差异 19：原为纯文本角色）
        auto* status_label = new QLabel(status, card);
        status_label->setObjectName("nodeTag");
        status_label->setProperty("tagRole", status_ok ? QStringLiteral("ok")
                                                       : QStringLiteral("warn"));
        top->addWidget(status_label, 0, Qt::AlignTop);
    }
    layout->addLayout(top);

    if (!capabilities.isEmpty()) {
        // 原型 .caps 的 .tag.gray 灰底徽标
        auto* caps = new QHBoxLayout();
        caps->setSpacing(6);
        for (const QString& cap : capabilities) {
            auto* cap_label = new QLabel(cap, card);
            cap_label->setObjectName("nodeTag");
            cap_label->setProperty("tagRole", QStringLiteral("cap-muted"));
            caps->addWidget(cap_label);
        }
        caps->addStretch(1);
        layout->addLayout(caps);
    }

    if (!footer.isEmpty() && actions_row == nullptr) {
        auto* footer_label = new QLabel(footer, card);
        footer_label->setObjectName("summaryCaption");
        footer_label->setWordWrap(true);
        layout->addWidget(footer_label);
    }
    if (actions_row != nullptr) {
        // 原型 .n-foot：操作钮在卡内底部行左端，说明文字右端
        auto* foot = new QHBoxLayout();
        foot->setSpacing(8);
        foot->addWidget(actions_row, 0, Qt::AlignVCenter);
        foot->addStretch(1);
        if (!footer.isEmpty()) {
            auto* footer_label = new QLabel(footer, card);
            footer_label->setObjectName("summaryCaption");
            foot->addWidget(footer_label, 0, Qt::AlignVCenter);
        }
        layout->addLayout(foot);
    }
    return card;
}

QTableWidget* data_table(const QStringList& headers, const QStringList& rows,
                         QWidget* parent)
{
    QVector<DataTableRow> typed_rows;
    typed_rows.reserve(rows.size());
    for (const QString& row : rows) {
        DataTableRow typed_row;
        const QStringList cells = row.split('\t');
        typed_row.reserve(cells.size());
        for (const QString& cell : cells) typed_row.append(DataTableCell::text(cell));
        typed_rows.append(std::move(typed_row));
    }
    return data_table(headers, typed_rows, parent);
}

QTableWidget* data_table(const QStringList& headers,
                         const QVector<DataTableRow>& rows, QWidget* parent)
{
    auto* table = new QTableWidget(parent);
    table->setObjectName("taskTable");
    table->setColumnCount(headers.size());
    table->setHorizontalHeaderLabels(headers);
    table->setRowCount(rows.size());
    table->verticalHeader()->setVisible(false);
    table->horizontalHeader()->setStretchLastSection(false);
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    table->setShowGrid(false);
    table->verticalHeader()->setMinimumSectionSize(48);
    new ui::TableCorners(table);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);

    for (int r = 0; r < rows.size(); ++r) {
        const DataTableRow& cells = rows.at(r);
        for (int c = 0; c < headers.size() && c < cells.size(); ++c) {
            const DataTableCell& cell = cells.at(c);
            auto* item = new QTableWidgetItem();
            item->setFlags(Qt::ItemIsSelectable | Qt::ItemIsEnabled);
            item->setToolTip(cell.secondary.isEmpty()
                                 ? cell.primary
                                 : cell.primary + QStringLiteral("\n") + cell.secondary);
            table->setItem(r, c, item);

            if (cell.kind == DataTableCell::Kind::Text) {
                item->setText(cell.primary);
            } else if (cell.kind == DataTableCell::Kind::TitleWithDetail) {
                auto* content = new QWidget(table);
                auto* layout = new QVBoxLayout(content);
                layout->setContentsMargins(12, 5, 8, 5);
                layout->setSpacing(2);
                auto* title = new ui::ElidedLabel(cell.primary, content);
                title->setObjectName("rowLabel");
                auto* detail = new QLabel(cell.secondary, content);
                detail->setObjectName("summaryCaption");
                layout->addWidget(title);
                if (!cell.secondary.isEmpty()) layout->addWidget(detail);
                table->setCellWidget(r, c, content);
            } else if (cell.kind == DataTableCell::Kind::Badge) {
                auto* content = new QWidget(table);
                auto* layout = new QHBoxLayout(content);
                layout->setContentsMargins(12, 0, 8, 0);
                layout->setSpacing(0);
                auto* badge = new QLabel(cell.primary, content);
                badge->setObjectName("tableBadge");
                const char* role = "muted";
                switch (cell.badge_role) {
                    case DataTableBadgeRole::Accent: role = "accent"; break;
                    case DataTableBadgeRole::Success: role = "success"; break;
                    case DataTableBadgeRole::Warning: role = "warn"; break;
                    case DataTableBadgeRole::Danger: role = "danger"; break;
                    case DataTableBadgeRole::Info: role = "info"; break;
                    case DataTableBadgeRole::Muted: role = "muted"; break;
                }
                badge->setProperty("badgeRole", role);
                layout->addWidget(badge, 0, Qt::AlignVCenter | Qt::AlignLeft);
                table->setCellWidget(r, c, content);
            }
        }
    }
    table->resizeRowsToContents();
    table->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    table->setMinimumHeight(table->horizontalHeader()->sizeHint().height()
                            + qMax(48, table->verticalHeader()->length()) + 6);
    return table;
}

QWidget* setting_row(const QString& label, const QString& description,
                     QWidget* control, QWidget* parent)
{
    auto* row = new QWidget(parent);
    auto* layout = new QHBoxLayout(row);
    layout->setContentsMargins(0, 8, 0, 8);
    layout->setSpacing(12);

    auto* text = new QVBoxLayout();
    text->setSpacing(2);
    auto* label_widget = new QLabel(label, row);
    // 差异 33:行标签走 #rowLabel(原型 .s-label/.f-info b 13px 正文色)
    label_widget->setObjectName("rowLabel");
    text->addWidget(label_widget);
    if (!description.isEmpty()) {
        auto* desc_widget = new QLabel(description, row);
        desc_widget->setObjectName("summaryCaption");
        desc_widget->setWordWrap(true);
        text->addWidget(desc_widget);
    }
    layout->addLayout(text, 1);
    if (control) {
        layout->addWidget(control, 0, Qt::AlignRight);
    }
    return row;
}

QWidget* segmented_control(QComboBox* model, const QStringList& labels,
                           QWidget* parent)
{
    auto* container = new QWidget(parent);
    container->setObjectName("viewSegmented");
    // 普通 QWidget 不绘制样式表背景，打开 WA_StyledBackground 才有底纹
    container->setAttribute(Qt::WA_StyledBackground, true);
    auto* box = new QHBoxLayout(container);
    box->setContentsMargins(3, 3, 3, 3);
    box->setSpacing(0);
    auto* group = new QButtonGroup(container);
    for (int i = 0; i < labels.size(); ++i) {
        auto* button = new QPushButton(labels.at(i), container);
        button->setObjectName("viewSegmentButton");
        button->setCheckable(true);
        button->setCursor(Qt::PointingHandCursor);
        group->addButton(button, i);
        box->addWidget(button);
        // 外观归按钮组；model 仍持有数据与 currentData()。
        QObject::connect(button, &QPushButton::clicked, model,
                         [model, i]() { model->setCurrentIndex(i); });
    }
    // 反向同步：model 被程序化重置时高亮跟随，按钮不残留旧选中。
    QObject::connect(model, &QComboBox::currentIndexChanged, group,
                     [group](int index) {
                         if (auto* button = group->button(index)) {
                             button->setChecked(true);
                         }
                     });
    // 初建即对齐 model 当前项（model 可能已在非 0 档，如 refresh 恢复筛选）
    if (auto* button = group->button(model->currentIndex())) {
        button->setChecked(true);
    }
    return container;
}

} // namespace falcon::desktop::proto
