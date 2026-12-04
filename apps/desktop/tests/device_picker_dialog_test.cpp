/**
 * @file device_picker_dialog_test.cpp
 * @brief 「发送到其他设备」目标设备选择回归测试（todo UI-D2D-001）
 *
 * 钉住用户确认的设计方向：
 * - 候选仅显示已配对设备；在线可选，离线置灰带原因（保留在列表但不可选）
 * - 无任何候选时空态文案 + 发送按钮不可用
 * - 全量替换后仍在线的既有选中项保持选中；离线设备永远不被视为有效选中
 *
 * 自定义 main（QApplication 级，无 gtest_main）；与 download_page_test
 * 同口径：无显示环境回落 offscreen。
 */

#include "dialogs/device_picker_dialog.hpp"

#include <QAbstractItemView>
#include <QApplication>
#include <QListWidget>
#include <QPushButton>
#include <gtest/gtest.h>

#include <memory>

namespace falcon::desktop {
namespace {

class DevicePickerDialogTest : public ::testing::Test {
protected:
    void SetUp() override { dialog_ = std::make_unique<DevicePickerDialog>(); }
    void TearDown() override { dialog_.reset(); }

    QListWidget* device_list() const
    {
        return dialog_->findChild<QListWidget*>("deviceList");
    }
    QPushButton* send_button() const
    {
        return dialog_->findChild<QPushButton*>("sendButton");
    }

    std::unique_ptr<DevicePickerDialog> dialog_;
};

TEST_F(DevicePickerDialogTest, OnlineSelectableOfflineGrayedWithReason)
{
    QVector<DevicePickRow> rows;
    rows.append({QStringLiteral("aa11"), QStringLiteral("FLCN-AAAA"), true, {}});
    rows.append({QStringLiteral("bb22"), QStringLiteral("FLCN-BBBB"), false,
                 QStringLiteral("rpc probe failed")});
    dialog_->populate(rows);

    ASSERT_EQ(device_list()->count(), 2);

    auto* online = device_list()->item(0);
    ASSERT_NE(online, nullptr);
    EXPECT_TRUE(online->text().contains(QStringLiteral("FLCN-AAAA（在线）")));
    EXPECT_TRUE(online->flags() & Qt::ItemIsSelectable);
    EXPECT_EQ(online->data(Qt::UserRole + 1).toString(), QStringLiteral("aa11"));

    auto* offline = device_list()->item(1);
    ASSERT_NE(offline, nullptr);
    // 离线文案带机器可读原因（设计方向：置灰带原因提示）
    EXPECT_TRUE(offline->text().contains(QStringLiteral("FLCN-BBBB（离线：rpc probe failed）")));
    EXPECT_FALSE(offline->flags() & Qt::ItemIsSelectable);

    // 选中在线行 → id/名字可取，发送按钮亮起
    device_list()->setCurrentRow(0);
    EXPECT_EQ(dialog_->selected_device_id(), QStringLiteral("aa11"));
    EXPECT_EQ(dialog_->selected_device_name(), QStringLiteral("FLCN-AAAA"));
    ASSERT_NE(send_button(), nullptr);
    EXPECT_TRUE(send_button()->isEnabled());

    // 焦点落离线行也不产生有效选中（flags 兜底，发送按钮仍按在线选中判定）
    device_list()->setCurrentRow(1);
    EXPECT_EQ(dialog_->selected_device_id(), QString());
    EXPECT_EQ(dialog_->selected_device_name(), QString());
    EXPECT_FALSE(send_button()->isEnabled());
}

TEST_F(DevicePickerDialogTest, EmptyStateShowsDisabledPlaceholder)
{
    dialog_->populate({});

    EXPECT_EQ(dialog_->device_count(), 0);
    ASSERT_EQ(device_list()->count(), 1);
    auto* placeholder = device_list()->item(0);
    ASSERT_NE(placeholder, nullptr);
    EXPECT_EQ(placeholder->text(), QStringLiteral("暂无已配对设备"));
    EXPECT_FALSE(placeholder->flags() & Qt::ItemIsSelectable);
    EXPECT_EQ(dialog_->selected_device_id(), QString());
    ASSERT_NE(send_button(), nullptr);
    EXPECT_FALSE(send_button()->isEnabled());
}

TEST_F(DevicePickerDialogTest, KeepsSelectionWhenStillOnline)
{
    QVector<DevicePickRow> rows;
    rows.append({QStringLiteral("aa11"), QStringLiteral("FLCN-AAAA"), true, {}});
    rows.append({QStringLiteral("bb22"), QStringLiteral("FLCN-BBBB"), true, {}});
    dialog_->populate(rows);
    device_list()->setCurrentRow(1);
    ASSERT_EQ(dialog_->selected_device_id(), QStringLiteral("bb22"));

    // 轮询全量替换：bb22 仍在线 → 选中保持（对话框常驻时 ~1s 刷新不打断选择）
    dialog_->populate(rows);
    EXPECT_EQ(dialog_->selected_device_id(), QStringLiteral("bb22"));
    EXPECT_EQ(dialog_->selected_device_name(), QStringLiteral("FLCN-BBBB"));

    // bb22 消失 → 选中自然清空，发送按钮熄灭
    QVector<DevicePickRow> only_a;
    only_a.append({QStringLiteral("aa11"), QStringLiteral("FLCN-AAAA"), true, {}});
    dialog_->populate(only_a);
    EXPECT_EQ(dialog_->selected_device_id(), QString());
    ASSERT_NE(send_button(), nullptr);
    EXPECT_FALSE(send_button()->isEnabled());
}

TEST_F(DevicePickerDialogTest, SelectedOfflineCannotBeKept)
{
    QVector<DevicePickRow> rows;
    rows.append({QStringLiteral("aa11"), QStringLiteral("FLCN-AAAA"), true, {}});
    dialog_->populate(rows);
    device_list()->setCurrentRow(0);
    ASSERT_EQ(dialog_->selected_device_id(), QStringLiteral("aa11"));

    // 同一设备翻成离线：不再恢复选中（在线态是选中有效的唯一口径）
    QVector<DevicePickRow> offline_a;
    offline_a.append({QStringLiteral("aa11"), QStringLiteral("FLCN-AAAA"), false,
                      QStringLiteral("rpc probe failed")});
    dialog_->populate(offline_a);
    EXPECT_EQ(dialog_->selected_device_id(), QString());
    ASSERT_NE(send_button(), nullptr);
    EXPECT_FALSE(send_button()->isEnabled());
}

} // namespace
} // namespace falcon::desktop

int main(int argc, char** argv)
{
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("falcon"));
    QApplication::setApplicationName(QStringLiteral("falcon-device-picker-test"));
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}
