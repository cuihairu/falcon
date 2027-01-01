/**
 * @file proto_widgets.hpp
 * @brief ui-next 原型的通用 UI 组件（供 16 个新增页面复用）
 *
 * 这些组件严格复用现有 QSS objectName（sectionLabel / summaryCard /
 * summaryValue / summaryCaption / navTab / primaryButton / separatorLine）
 * 与主题图标，保证换肤自动生效、风格与既有页面一致，不需要新增样式规则。
 *
 * 组件全部是纯布局拼装，不持有业务状态；数据由调用方以 QString 传入。
 *
 * @author Falcon Team
 * @date 2026-11-27
 */

#pragma once

#include "utils/icon_utils.hpp"

#include <QWidget>

#include <QString>
#include <QStringList>
#include <QVector>

#include <utility>

#include <QLabel>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

class QComboBox;

namespace falcon::desktop::proto {

/** 页面标题区：大标题 + 副标题（复用 heroTitle / heroDescription） */
QWidget* page_header(const QString& title, const QString& subtitle, QWidget* parent);

/**
 * 提示条：左侧信息图标 + 一段文字（对应原型 .notice）。
 * @param accent true=强调色（暖橙顶点），false=中性信息
 */
QWidget* notice(const QString& text, QWidget* parent, bool accent = false);

/**
 * 卡片区块：白底圆角容器 + 区块标题（对应原型 .section-card）。
 * 返回卡片 widget，调用方把自己的内容 addWidget 进 returned->layout()。
 */
QWidget* section_card(const QString& title, QWidget* parent, int margin = 16);

/** 统计卡：大数字 + 说明（复用 summaryCard / summaryValue / summaryCaption） */
QWidget* stat_card(const QString& value, const QString& caption, QWidget* parent);

/**
 * 主题图标版 action_card（对应原型 .airdrop-card）：40×40 accent-soft 图标盘
 * （.a-ico）+ 标题/副标题 + 尾端禁用灰 chevron（.a-arrow）。位图取调用
 * 时刻主题，主题切换后随页面 refresh() 重建。
 */
QWidget* action_card(icons::Id icon, const QString& title,
                     const QString& subtitle, QWidget* parent,
                     QObject* receiver, const char* member);

/** 步骤流程条：1 → 2 → 3（对应原型 .flow） */
QWidget* flow_steps(const QStringList& steps, QWidget* parent);

/**
 * 带标题/正文/副行的步骤流程条（对应原型 .flow 的三段内容步，如账号页
 * 「阶段 1 / 设备配对 / 匹配码 · 无账号」）：标题 accent 粗体，正文正文色，
 * 副行灰小字。三列表长度须一致；bodies/subs 中的空串跳过对应行。
 */
QWidget* flow_steps_titled(const QStringList& titles, const QStringList& bodies,
                           const QStringList& subs, QWidget* parent);

/** 只读信息行：字段名 + 值（对应原型 .detail-grid 的单格） */
QWidget* info_cell(const QString& label, const QString& value, QWidget* parent);

/// Insert soft line breaks into long unbroken strings (URLs, paths) so
/// word-wrapped labels cannot stretch the host dialog horizontally.
QString wrap_long_value(const QString& text, int max_chars = 48);

/** 设置行：标题 + 说明 + 右侧控件（对应原型 .setting-row） */
QWidget* setting_row(const QString& label, const QString& description,
                     QWidget* control, QWidget* parent);

/**
 * 节点卡：图标 + 名称 + 副标题 + 状态标签 + 能力标签 + 底部操作。
 * 用于「我的设备」「NAS 节点」「接收方」等卡片。
 * 形态对齐原型 .node-card：.n-ico 为 34×34 accent-soft 底 accent 色图标；
 * 状态/能力是 .tag 软底徽标（ok=绿软底、warn=琥珀软底、能力=灰底）。
 * @param icon 顶部图标（取调用时刻主题 token 的位图，主题切换后需页面
 *             refresh() 重建卡片才会按新主题重绘）
 * @param status 状态文字（在线/离线/第一期…）
 * @param status_ok true=ok 徽标（绿软底），false=warn 徽标（琥珀软底）
 * @param capabilities 能力标签列表（如 SMB3/原生包；灰底）
 * @param footer 底部说明文字；与 actions_row 同给时并入底部一行右端
 * @param actions_row 底部操作控件（按钮组），置于卡内底部行左端
 */
QWidget* node_card(icons::Id icon, const QString& name,
                   const QString& subtitle, const QString& status, bool status_ok,
                   const QStringList& capabilities, const QString& footer,
                   QWidget* parent, QWidget* actions_row = nullptr);

enum class DataTableBadgeRole { Accent, Success, Warning, Danger, Info, Muted };

struct DataTableCell {
    enum class Kind { Text, TitleWithDetail, Badge };
    Kind kind = Kind::Text;
    QString primary;
    QString secondary;
    DataTableBadgeRole badge_role = DataTableBadgeRole::Muted;

    static DataTableCell text(QString value) {
        return {Kind::Text, std::move(value), {}, DataTableBadgeRole::Muted};
    }
    static DataTableCell title_with_detail(QString title, QString detail) {
        return {Kind::TitleWithDetail, std::move(title), std::move(detail),
                DataTableBadgeRole::Muted};
    }
    static DataTableCell badge(QString value, DataTableBadgeRole role) {
        return {Kind::Badge, std::move(value), {}, role};
    }
};

using DataTableRow = QVector<DataTableCell>;

/// 数据表格：保留旧式文本行兼容入口，并支持两行标题与语义徽标单元格。
QTableWidget* data_table(const QStringList& headers, const QStringList& rows,
                         QWidget* parent);
QTableWidget* data_table(const QStringList& headers,
                         const QVector<DataTableRow>& rows, QWidget* parent);

/**
 * 分段选择器（对应原型 .segmented，并列分段非下拉）：checkable 按钮组 +
 * 隐藏 QComboBox model 持有数据与当前项；model 程序化改选中（如恢复上次
 * 配置）时按钮高亮跟随。同 DiscoveryPage::make_segmented 形态，供 proto 页
 * 复用（对应共享形态，两边不一致属临时态）。
 */
QWidget* segmented_control(QComboBox* model, const QStringList& labels,
                           QWidget* parent);

} // namespace falcon::desktop::proto
