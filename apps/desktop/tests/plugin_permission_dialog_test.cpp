/**
 * @file plugin_permission_dialog_test.cpp
 * @brief Permission dialog regression (PLUGIN-MARKET-001)
 *
 * Pins the design direction:
 * - Shows the plugin name, version, publisher and declared permissions
 *   (known ones localized, unknown ones passed through verbatim).
 * - "Allow and install" writes the grant into the shared store; cancel
 *   leaves no grant behind.
 * - Grants bind to (plugin, publisher); an expanded permission set requires
 *   a fresh approval (guaranteed by the store's coverage semantics).
 *
 * Custom main (QApplication level, no gtest_main); offscreen fallback without
 * a display.
 */

#include "dialogs/plugin_permission_dialog.hpp"

#include <falcon/drives/market_permissions.hpp>

#include <QApplication>
#include <QDialog>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <memory>
#include <string>

namespace falcon::desktop {
namespace {

namespace fs = std::filesystem;

class PluginPermissionDialogTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = fs::temp_directory_path() /
            ("falcon-perm-dlg-" + std::to_string(
                std::chrono::steady_clock::now().time_since_epoch().count()));
        fs::create_directories(dir_);
        store_ = std::make_unique<falcon::drives::MarketPermissionStore>(
            (dir_ / "permissions.json").string());
        dialog_ = std::make_unique<PluginPermissionDialog>(
            QStringLiteral("alpha-plugin"), QStringLiteral("1.2.3"),
            QStringLiteral("falcon-test-publisher"),
            std::vector<std::string>{"network", "storage"},
            store_.get());
    }

    void TearDown() override {
        dialog_.reset();
        store_.reset();
        fs::remove_all(dir_);
    }

    QPushButton* approve_button() const {
        return dialog_->findChild<QPushButton*>("approveButton");
    }

    fs::path dir_;
    std::unique_ptr<falcon::drives::MarketPermissionStore> store_;
    std::unique_ptr<PluginPermissionDialog> dialog_;
};

TEST_F(PluginPermissionDialogTest, RendersPluginMetadataAndPermissions) {
    auto* title = dialog_->findChild<QLabel*>("pluginTitleLabel");
    ASSERT_NE(title, nullptr);
    EXPECT_EQ(title->text(), QStringLiteral("alpha-plugin"));

    auto* publisher = dialog_->findChild<QLabel*>("publisherLabel");
    ASSERT_NE(publisher, nullptr);
    EXPECT_TRUE(publisher->text().contains(QStringLiteral("1.2.3")));
    EXPECT_TRUE(publisher->text().contains(QStringLiteral("falcon-test-publisher")));

    auto* list = dialog_->findChild<QListWidget*>("permissionsList");
    ASSERT_NE(list, nullptr);
    ASSERT_EQ(list->count(), 2);
    // Known permissions render their localized description, never the raw id.
    EXPECT_FALSE(list->item(0)->text().contains(QStringLiteral("network")));
    EXPECT_FALSE(list->item(1)->text().contains(QStringLiteral("storage")));
}

TEST_F(PluginPermissionDialogTest, ApproveRecordsGrantAndAccepts) {
    ASSERT_NE(approve_button(), nullptr);
    dialog_->show();
    approve_button()->click();

    EXPECT_EQ(dialog_->result(), QDialog::Accepted);
    EXPECT_TRUE(store_->approved("alpha-plugin", "falcon-test-publisher",
                                 {"network"}));
    // A superset request is an expansion and must ask again.
    EXPECT_FALSE(store_->approved("alpha-plugin", "falcon-test-publisher",
                                  {"network", "execute"}));
}

TEST_F(PluginPermissionDialogTest, DenyLeavesNoGrant) {
    dialog_->reject();
    EXPECT_EQ(dialog_->result(), QDialog::Rejected);
    EXPECT_FALSE(store_->approved("alpha-plugin", "falcon-test-publisher",
                                  {"network"}));
}

TEST_F(PluginPermissionDialogTest, UnknownPermissionPassesThrough) {
    EXPECT_EQ(PluginPermissionDialog::permission_description(
                  QStringLiteral("strange-capability")),
              QStringLiteral("strange-capability"));
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-market-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
