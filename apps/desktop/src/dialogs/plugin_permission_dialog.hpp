/**
 * @file plugin_permission_dialog.hpp
 * @brief Permission approval dialog for signed market plugins (PLUGIN-MARKET-001)
 *
 * Shown once per plugin when installing from a signed market index. Displays
 * the plugin name, version, verified publisher identity and the declared
 * permission list; approving records the grant into the shared
 * MarketPermissionStore so later installs of the same (plugin, publisher)
 * pair pass without asking again — unless the permission set expands or the
 * publisher identity changes.
 *
 * @author Falcon Team
 * @date 2026-12-26
 */

#pragma once

#include <QDialog>
#include <QString>

#include <string>
#include <vector>

class QLabel;
class QListWidget;
class QPushButton;

namespace falcon::drives {
class MarketPermissionStore;
}

namespace falcon::desktop {

/**
 * @brief Approve or deny one plugin's declared permissions.
 *
 * Approval is recorded in the shared permission store; denial installs
 * nothing for this plugin but leaves other plugins in the index untouched.
 */
class PluginPermissionDialog : public QDialog
{
    Q_OBJECT

public:
    PluginPermissionDialog(const QString& plugin_name,
                           const QString& version,
                           const QString& publisher_id,
                           const std::vector<std::string>& permissions,
                           falcon::drives::MarketPermissionStore* store,
                           QWidget* parent = nullptr);

    /// Localized description for a known permission; unknown names pass
    /// through unchanged so new capabilities stay visible.
    static QString permission_description(const QString& name);

private:
    void on_approve();

    std::string plugin_name_;
    std::string publisher_id_;
    std::vector<std::string> permissions_;
    falcon::drives::MarketPermissionStore* store_;  // not owned

    QListWidget* permissions_list_ = nullptr;
    QPushButton* approve_button_ = nullptr;
    QLabel* error_label_ = nullptr;
};

} // namespace falcon::desktop
