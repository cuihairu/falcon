/**
 * @file tray_menu.cpp
 * @brief 托盘右键菜单装配实现（原型 ui-next 屏「tray-windows」）
 *
 * 项集/文案/图标/分隔线/勾选项与原型对齐；行为经 TrayMenuHooks 注入，
 * 装配本身不持有产品状态（sandbox/测试传空实现）。
 *
 * @author Falcon Team
 * @date 2026-12-08
 */

#include "widgets/tray_menu.hpp"

#include <QAction>
#include <QActionGroup>
#include <QCoreApplication>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMessageBox>
#include <QObject>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWidget>
#include <QWidgetAction>

#include "utils/icon_utils.hpp"

namespace falcon::desktop {

const char kTrayQuitActionText[] = "退出 Falcon";

QMenu* build_tray_menu(QWidget* parent, const TrayMenuHooks& hooks,
                       bool float_enabled, bool autostart_enabled)
{
    // Match the prototype .tray-menu dimensions and spacing: 232px wide,
    // 6px menu padding, 9px header padding (7px top / 9px bottom) plus 5px
    // bottom clearance, 2px brand/summary gap and 6px brand icon gap.
    QMenu* menu = new QMenu(parent);
    menu->setObjectName(QStringLiteral("trayMenu"));
    // Do not cap the width: Qt lays out tab-aligned shortcut hints against
    // the menu sizeHint, so a hard maximum would clip the right-hand hints.
    menu->setMinimumWidth(232);

    auto* header = new QWidget(menu);
    header->setObjectName("trayMenuHeader");
    auto* header_layout = new QVBoxLayout(header);
    header_layout->setContentsMargins(9, 7, 9, 14);
    header_layout->setSpacing(2);
    auto* brand_row = new QHBoxLayout();
    brand_row->setContentsMargins(0, 0, 0, 0);
    brand_row->setSpacing(6);
    auto* mark = new QLabel(header);
    mark->setObjectName("trayMenuMark");
    mark->setPixmap(icons::themed(icons::Id::FalconGlyph, icons::ColorRole::Accent)
                        .pixmap(QSize(16, 16)));
    auto* brand = new QLabel(QStringLiteral("Falcon"), header);
    brand->setObjectName("trayMenuBrand");
    brand_row->addWidget(mark, 0, Qt::AlignVCenter);
    brand_row->addWidget(brand, 1, Qt::AlignVCenter);
    auto* summary = new QLabel(header);
    summary->setObjectName("trayMenuSummary");
    header_layout->addLayout(brand_row);
    header_layout->addWidget(summary);
    auto* divider = new QFrame(header);
    divider->setObjectName("trayMenuDivider");
    divider->setFrameShape(QFrame::HLine);
    divider->setFrameShadow(QFrame::Plain);
    header_layout->addWidget(divider);
    auto* header_action = new QWidgetAction(menu);
    header_action->setDefaultWidget(header);
    menu->addAction(header_action);
    QObject::connect(menu, &QMenu::aboutToShow, menu, [summary, hooks]() {
        summary->setText(hooks.summary ? hooks.summary() : QString());
    });

    // The prototype renders right-aligned kbd hints after a tab character.
    auto* show_action = menu->addAction(QObject::tr("显示 / 隐藏主界面") +
                                        QStringLiteral("\t左键单击"));
    if (hooks.toggle_main) {
        QObject::connect(show_action, &QAction::triggered, hooks.toggle_main);
    }

    // Keep the hint text aligned with the prototype; the real Ctrl+N binding
    // remains on the main window QAction(QKeySequence::New).
    auto* new_task_action =
        menu->addAction(QObject::tr("新建下载") + QStringLiteral("\tCtrl N"));
    new_task_action->setIcon(
        icons::themed(icons::Id::Plus, icons::ColorRole::TextSecondary));
    if (hooks.new_task) {
        QObject::connect(new_task_action, &QAction::triggered, hooks.new_task);
    }

    auto* pause_all_action = menu->addAction(QObject::tr("全部暂停"));
    pause_all_action->setIcon(
        icons::themed(icons::Id::Pause, icons::ColorRole::TextSecondary));
    auto* resume_action = menu->addAction(QObject::tr("继续已暂停任务"));
    resume_action->setIcon(
        icons::themed(icons::Id::Play, icons::ColorRole::TextSecondary));
    if (hooks.pause_all) {
        QObject::connect(pause_all_action, &QAction::triggered, hooks.pause_all);
    }
    if (hooks.resume_paused) {
        QObject::connect(resume_action, &QAction::triggered, hooks.resume_paused);
    }
    QObject::connect(menu, &QMenu::aboutToShow, menu,
                     [hooks, pause_all_action, resume_action]() {
        const auto counts = hooks.task_action_counts
            ? hooks.task_action_counts() : qMakePair(0, 0);
        pause_all_action->setEnabled(counts.first > 0);
        resume_action->setEnabled(counts.second > 0);
    });

    // UIP-034: first separator after Resume paused tasks and before Show pair code (prototype tm-sep)
    menu->addSeparator();

    auto* show_code_action = menu->addAction(QObject::tr("展示传送码"));
    show_code_action->setIcon(
        icons::themed(icons::Id::QrCode, icons::ColorRole::TextSecondary));
    if (hooks.show_code) {
        QObject::connect(show_code_action, &QAction::triggered, hooks.show_code);
    }

    // 悬浮速度窗：提供三态策略钩子时升级为子菜单（ui-next 三态：
    // 永久关闭 / 总显示 / 仅下载时显示），否则保留旧布尔勾选项
    if (hooks.set_float_policy) {
        auto* float_menu = new QMenu(QObject::tr("悬浮速度窗"), menu);
        float_menu->setObjectName(QStringLiteral("trayMenuSub"));
        float_menu->menuAction()->setIcon(
            icons::themed(icons::Id::Bolt, icons::ColorRole::TextSecondary));
        auto* policy_group = new QActionGroup(float_menu);
        policy_group->setExclusive(true);
        const int current = hooks.float_policy ? hooks.float_policy()
                                               : (float_enabled ? 1 : 0);
        const QStringList labels = {QObject::tr("永久关闭"), QObject::tr("总显示"),
                                    QObject::tr("仅下载时显示")};
        QVector<QAction*> policy_actions;
        for (int i = 0; i < labels.size(); ++i) {
            QAction* action = float_menu->addAction(labels.at(i));
            action->setCheckable(true);
            action->setChecked(i == current);
            policy_group->addAction(action);
            policy_actions.push_back(action);
            QObject::connect(action, &QAction::triggered, menu,
                             [hooks, i] { hooks.set_float_policy(i); });
        }
        // UIP-031: after policy changed in settings or elsewhere, sync latest check state when menu is expanded again
        auto sync_policy = [hooks, float_enabled, policy_actions]() {
            const int cur = hooks.float_policy ? hooks.float_policy()
                                              : (float_enabled ? 1 : 0);
            for (int i = 0; i < policy_actions.size(); ++i) {
                policy_actions.at(i)->setChecked(i == cur);
            }
        };
        QObject::connect(float_menu, &QMenu::aboutToShow, float_menu, sync_policy);
        QObject::connect(menu, &QMenu::aboutToShow, menu, sync_policy);
        menu->addMenu(float_menu);
    } else {
        // 悬浮速度窗开关（checkable）：走设置页 setter → 既有显隐/落盘接线
        auto* float_action = menu->addAction(QObject::tr("悬浮速度窗"));
        float_action->setIcon(
            icons::themed(icons::Id::Bolt, icons::ColorRole::TextSecondary));
        float_action->setCheckable(true);
        float_action->setChecked(float_enabled);
        if (hooks.set_float_enabled) {
            QObject::connect(float_action, &QAction::toggled, hooks.set_float_enabled);
        }
    }

    // 开机自动启动开关（todo UI-TRAY-002）：平台注册本体即持久化，
    // 勾选态按实际注册回填，不另落 QSettings
    auto* autostart_action = menu->addAction(QObject::tr("开机自动启动"));
    autostart_action->setCheckable(true);
    autostart_action->setChecked(autostart_enabled);
    if (hooks.set_autostart) {
        QObject::connect(autostart_action, &QAction::toggled, parent,
                [autostart_action, hooks, parent](bool on) {
                    QString error;
                    if (hooks.set_autostart(on, &error)) {
                        return;
                    }
                    // 失败：回翻勾选（阻断重入）并提示原因
                    const QSignalBlocker blocker(autostart_action);
                    autostart_action->setChecked(!on);
                    QMessageBox::warning(
                        parent, QObject::tr("开机自动启动"),
                        QObject::tr("设置开机自动启动失败：%1").arg(error));
                });
    }

    // UIP-034: second separator after Launch at startup and before Settings
    menu->addSeparator();

    auto* settings_action = menu->addAction(QObject::tr("设置"));
    settings_action->setIcon(
        icons::themed(icons::Id::Settings, icons::ColorRole::TextSecondary));
    if (hooks.open_settings) {
        QObject::connect(settings_action, &QAction::triggered, hooks.open_settings);
    }

    auto* quit_action = menu->addAction(QCoreApplication::translate("falcon::desktop", kTrayQuitActionText));
    quit_action->setIcon(
        icons::themed(icons::Id::X, icons::ColorRole::TextSecondary));
    if (hooks.quit) {
        QObject::connect(quit_action, &QAction::triggered, hooks.quit);
    }

    return menu;
}

}  // namespace falcon::desktop
